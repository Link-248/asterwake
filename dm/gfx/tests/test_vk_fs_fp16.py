"""The Android renderer's vka_spv_fs_fp16 (dm/gfx/vk_android/vka_spv_fp16.inc, DM_VK_FS_FP16): conservative RelaxedPrecision (FP16) decoration for fragment shaders.

Verifies taint safety (UVs, Dref, FragCoord, FragDepth, bitcasts, conversions, derivatives, StorageBuffer/ImageWrite stores, discard conditions, NoContraction,
extreme constants, Uniform loads, Flat/NoPerspective inputs), non-fragment no-op, idempotency, interaction with vka_spv_fout_finite, SPIR-V validation under both
vulkan1.1 and vulkan1.3, coverage on real Maxwell (SM50) and Ampere (SM86) fragment shaders translated by dmsh_xlate, and pass latency (< 0.05 ms/shader)."""
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
VKA = HERE.parent / 'vk_android'
TOOLS = HERE.parent / 'tools'
XLATE = TOOLS / 'dmsh_xlate_bin' / 'dmsh_xlate'

sys.path.insert(0, str(HERE))
sys.path.insert(0, str(TOOLS))
import test_dmsh_indexed_interp as mx_fix  # noqa: E402
import test_dmsh_ampere_rules as amp_rules  # noqa: E402
import vk_android_spv as spv_mod  # noqa: E402

HARNESS_C = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "vka_spvpatch.h"

static uint32_t *read_spv(const char *path, size_t *out_nw) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || (sz & 3)) { fclose(f); return NULL; }
    uint32_t *w = malloc((size_t)sz);
    if (!w) { fclose(f); return NULL; }
    size_t n = fread(w, 4, (size_t)sz / 4, f);
    fclose(f);
    *out_nw = n;
    return w;
}

static int write_spv(const char *path, const uint32_t *w, size_t nw) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    size_t ok = fwrite(w, 4, nw, f) == nw;
    fclose(f);
    return (int)ok;
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    const char *cmd = argv[1];
    size_t nw = 0;
    uint32_t *in = read_spv(argv[2], &nw);
    if (!in) return 3;

    if (!strcmp(cmd, "run")) {
        int mode = atoi(argv[4]);
        uint32_t *out = NULL; size_t onw = 0;
        int ndec = vka_spv_fs_fp16(in, nw, &out, &onw, mode);
        if (ndec == 0) {
            if (out != NULL || onw != 0) { free(out); free(in); return 4; }
            printf("0\n");
            free(in);
            return 0;
        }
        if (!out || onw != nw + (size_t)ndec * 3u) { free(out); free(in); return 5; }
        if (!write_spv(argv[3], out, onw)) { free(out); free(in); return 6; }
        // Idempotency check: second pass must decorate 0 additional IDs with zero allocation
        uint32_t *out2 = (uint32_t *)(uintptr_t)1; size_t onw2 = 999;
        int ndec2 = vka_spv_fs_fp16(out, onw, &out2, &onw2, mode);
        free(out); free(in);
        if (ndec2 != 0 || out2 != NULL || onw2 != 0) return 7;
        printf("%d\n", ndec);
        return 0;
    }

    if (!strcmp(cmd, "nan_then_fp16")) {
        int mode = atoi(argv[4]);
        size_t fnw = 0; int sites = 0; char err[256] = "";
        uint32_t *fin = vka_spv_fout_finite(in, nw, 1, &fnw, &sites, err, sizeof err);
        free(in);
        if (!fin || sites <= 0) { fprintf(stderr, "fout_finite failed: %s\n", err); free(fin); return 8; }
        uint32_t *out = NULL; size_t onw = 0;
        int ndec = vka_spv_fs_fp16(fin, fnw, &out, &onw, mode);
        free(fin);
        if (ndec <= 0 || !out) { free(out); return 9; }
        if (!write_spv(argv[3], out, onw)) { free(out); return 10; }
        free(out);
        printf("%d %d\n", sites, ndec);
        return 0;
    }

    if (!strcmp(cmd, "bench")) {
        int mode = atoi(argv[3]);
        int iters = atoi(argv[4]);
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        long total = 0;
        for (int k = 0; k < iters; k++) {
            uint32_t *out = NULL; size_t onw = 0;
            total += vka_spv_fs_fp16(in, nw, &out, &onw, mode);
            free(out);
        }
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double ms = ((double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) * 1e-6) / (double)iters;
        printf("%.6f %ld\n", ms, total / iters);
        free(in);
        return 0;
    }

    free(in);
    return 11;
}
'''


def parse_spv_stats(spv_bytes):
    """Return (relaxed_ids, alu_ids, sample_ids, id_to_op) for a SPIR-V binary."""
    w = struct.unpack(f'<{len(spv_bytes) // 4}I', spv_bytes)
    relaxed = set()
    relaxed_counts = {}
    glsl_id = 0
    f32_types = set()
    v4f_types = set()
    id_op = {}
    id_ty = {}
    alu_ids = set()
    sample_ids = set()
    CORE_ALU = {127, 129, 131, 133, 136, 139, 141, 142, 143, 144, 145, 148}
    GLSL_ALU = {4, 6, 8, 9, 10, 13, 14, 15, 26, 27, 28, 29, 30, 31, 32, 37, 40, 43, 46, 48, 49, 50, 66, 67, 68, 69, 70, 71, 72, 79, 80, 81}
    NO_RES = {0, 8, 317, 56, 62, 63, 64, 99, 218, 219, 220, 221, 224, 225, 228, 264, 4416, 4445, 4448, 4449, 5294, 5295, 5364, 5365, 5380, 5630} | set(range(246, 258)) | set(range(4473, 4477))
    in_fn = False
    i = 5
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        x = w[i:i + n]
        i += n
        if op == 11 and n == 6 and struct.pack('<4I', *x[2:6]).startswith(b'GLSL.std.450\x00'):
            glsl_id = x[1]
        elif op == 71 and n >= 3 and x[2] == 0:
            relaxed.add(x[1])
            relaxed_counts[x[1]] = relaxed_counts.get(x[1], 0) + 1
        elif op == 22 and n >= 3 and x[2] == 32:
            f32_types.add(x[1])
        elif op == 23 and n >= 4 and x[2] in f32_types:
            f32_types.add(x[1])
            if x[3] == 4:
                v4f_types.add(x[1])
        elif op == 24 and n >= 4 and x[2] in f32_types:
            f32_types.add(x[1])
        elif op == 54:
            in_fn = True
        elif in_fn and op not in NO_RES and n >= 3 and op not in (55, 59):
            id_op[x[2]] = op
            id_ty[x[2]] = x[1]
            if x[1] in f32_types:
                if op in CORE_ALU or (op == 12 and glsl_id and n >= 5 and x[3] == glsl_id and x[4] in GLSL_ALU):
                    alu_ids.add(x[2])
                elif op in (87, 88) and x[1] in v4f_types:
                    sample_ids.add(x[2])
    return relaxed, relaxed_counts, alu_ids, sample_ids, id_op


def named_ids(spv_bytes):
    """Map OpName strings to numeric IDs from a SPIR-V binary."""
    w = struct.unpack(f'<{len(spv_bytes) // 4}I', spv_bytes)
    names = {}
    i = 5
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        if op == 5 and n >= 3:
            raw = struct.pack(f'<{n - 2}I', *w[i + 2:i + n])
            names[raw.split(b'\x00', 1)[0].decode('utf-8', 'replace')] = w[i + 1]
        i += n
    return names


def synthetic_fragment(v14=False):
    """Comprehensive fragment shader covering every safe FP16 pattern and every hard/forward FP32 taint root."""
    ep_extra = ' %ubo %ssbo %tex %dtex %stex %wimg' if v14 else ''
    ssbo_sc = 'StorageBuffer' if v14 else 'Uniform'
    ssbo_dec = 'Block' if v14 else 'BufferBlock'
    return f'''
               OpCapability Shader
               OpCapability StorageImageWriteWithoutFormat
      %glsl  = OpExtInstImport "GLSL.std.450"
               OpMemoryModel Logical GLSL450
               OpEntryPoint Fragment %main "main" %v_uv %v_norm %v_flat %v_nopersp %gl_FragCoord %out_col %out_inv %gl_FragDepth{ep_extra}
               OpExecutionMode %main OriginUpperLeft
               OpExecutionMode %main DepthReplacing
               OpName %uv_add "uv_add"
               OpName %uv_final "uv_final"
               OpName %bias_val "bias_val"
               OpName %tex_col "tex_col"
               OpName %tex_expl "tex_expl"
               OpName %tex_shuf "tex_shuf"
               OpName %tex_r "tex_r"
               OpName %in_norm "in_norm"
               OpName %in_flat "in_flat"
               OpName %in_nopersp "in_nopersp"
               OpName %ubo_val "ubo_val"
               OpName %norm_sq "norm_sq"
               OpName %norm_eps "norm_eps"
               OpName %norm_rsq "norm_rsq"
               OpName %norm_unit "norm_unit"
               OpName %ndotl "ndotl"
               OpName %ndotl_c "ndotl_c"
               OpName %lit_mul "lit_mul"
               OpName %lit_fma "lit_fma"
               OpName %lit_pow "lit_pow"
               OpName %lit_mix "lit_mix"
               OpName %lit_sel "lit_sel"
               OpName %lit_phi "lit_phi"
               OpName %lit_out "lit_out"
               OpName %fc_ld "fc_ld"
               OpName %fc_math "fc_math"
               OpName %fc_uv "fc_uv"
               OpName %fc_col "fc_col"
               OpName %fc_col_lit "fc_col_lit"
               OpName %depth_samp "depth_samp"
               OpName %depth_x "depth_x"
               OpName %depth_recon "depth_recon"
               OpName %dref_coord "dref_coord"
               OpName %dref_val "dref_val"
               OpName %dref_res "dref_res"
               OpName %dref_lit "dref_lit"
               OpName %fdepth_math "fdepth_math"
               OpName %bc_src "bc_src"
               OpName %bc_u "bc_u"
               OpName %bc_f "bc_f"
               OpName %bc_after "bc_after"
               OpName %conv_src "conv_src"
               OpName %conv_u "conv_u"
               OpName %conv_f "conv_f"
               OpName %big_mul "big_mul"
               OpName %big_add "big_add"
               OpName %big_clamp "big_clamp"
               OpName %big_after "big_after"
               OpName %nc_mul "nc_mul"
               OpName %nc_op "nc_op"
               OpName %inv_mul "inv_mul"
               OpName %inv_op "inv_op"
               OpName %ssbo_val "ssbo_val"
               OpName %img_val "img_val"
               OpName %deriv_src "deriv_src"
               OpName %deriv_dx "deriv_dx"
               OpName %kill_src "kill_src"
               OpName %already_rel "already_rel"
               OpDecorate %v_uv Location 0
               OpDecorate %v_norm Location 1
               OpDecorate %v_flat Location 2
               OpDecorate %v_flat Flat
               OpDecorate %v_nopersp Location 3
               OpDecorate %v_nopersp NoPerspective
               OpDecorate %gl_FragCoord BuiltIn FragCoord
               OpDecorate %out_col Location 0
               OpDecorate %out_inv Location 1
               OpDecorate %out_inv Invariant
               OpDecorate %gl_FragDepth BuiltIn FragDepth
               OpDecorate %ubo_st Block
               OpMemberDecorate %ubo_st 0 Offset 0
               OpDecorate %ubo DescriptorSet 0
               OpDecorate %ubo Binding 0
               OpDecorate %ssbo_st {ssbo_dec}
               OpMemberDecorate %ssbo_st 0 Offset 0
               OpDecorate %ssbo DescriptorSet 0
               OpDecorate %ssbo Binding 1
               OpDecorate %tex DescriptorSet 0
               OpDecorate %tex Binding 2
               OpDecorate %dtex DescriptorSet 0
               OpDecorate %dtex Binding 3
               OpDecorate %stex DescriptorSet 0
               OpDecorate %stex Binding 4
               OpDecorate %wimg DescriptorSet 0
               OpDecorate %wimg Binding 5
               OpDecorate %nc_op NoContraction
               OpDecorate %already_rel RelaxedPrecision
       %void = OpTypeVoid
         %fn = OpTypeFunction %void
       %bool = OpTypeBool
      %float = OpTypeFloat 32
       %uint = OpTypeInt 32 0
        %int = OpTypeInt 32 1
        %v2f = OpTypeVector %float 2
        %v3f = OpTypeVector %float 3
        %v4f = OpTypeVector %float 4
        %v2i = OpTypeVector %int 2
        %img = OpTypeImage %float 2D 0 0 0 1 Unknown
       %simg = OpTypeImage %float 2D 1 0 0 1 Unknown
       %rimg = OpTypeImage %float 2D 0 0 0 2 Unknown
         %si = OpTypeSampledImage %img
        %ssi = OpTypeSampledImage %simg
        %psi = OpTypePointer UniformConstant %si
       %pssi = OpTypePointer UniformConstant %ssi
      %primg = OpTypePointer UniformConstant %rimg
     %ubo_st = OpTypeStruct %v4f
       %pubo = OpTypePointer Uniform %ubo_st
      %pubof = OpTypePointer Uniform %v4f
    %ssbo_st = OpTypeStruct %v4f
      %pssbo = OpTypePointer {ssbo_sc} %ssbo_st
     %pssbof = OpTypePointer {ssbo_sc} %v4f
       %pv2f = OpTypePointer Input %v2f
       %pv3f = OpTypePointer Input %v3f
       %pv4f = OpTypePointer Input %v4f
      %pout4 = OpTypePointer Output %v4f
      %pout1 = OpTypePointer Output %float
         %i0 = OpConstant %int 0
        %i00 = OpConstantComposite %v2i %i0 %i0
         %f0 = OpConstant %float 0.0
       %f025 = OpConstant %float 0.25
        %f05 = OpConstant %float 0.5
         %f1 = OpConstant %float 1.0
         %f2 = OpConstant %float 2.0
       %fbig = OpConstant %float 100000.0
       %feps = OpConstant %float 0.000001
        %v2c = OpConstantComposite %v2f %f025 %f05
        %v3l = OpConstantComposite %v3f %f05 %f05 %f05
       %v4c1 = OpConstantComposite %v4f %f1 %f1 %f1 %f1
       %v_uv = OpVariable %pv2f Input
     %v_norm = OpVariable %pv3f Input
     %v_flat = OpVariable %pv4f Input
  %v_nopersp = OpVariable %pv2f Input
%gl_FragCoord = OpVariable %pv4f Input
    %out_col = OpVariable %pout4 Output
    %out_inv = OpVariable %pout1 Output
%gl_FragDepth = OpVariable %pout1 Output
        %ubo = OpVariable %pubo Uniform
       %ssbo = OpVariable %pssbo {ssbo_sc}
        %tex = OpVariable %psi UniformConstant
       %dtex = OpVariable %psi UniformConstant
       %stex = OpVariable %pssi UniformConstant
       %wimg = OpVariable %primg UniformConstant
       %main = OpFunction %void None %fn
         %l0 = OpLabel
      %in_uv = OpLoad %v2f %v_uv
    %in_norm = OpLoad %v3f %v_norm
    %in_flat = OpLoad %v4f %v_flat
 %in_nopersp = OpLoad %v2f %v_nopersp
    %ubo_ptr = OpAccessChain %pubof %ubo %i0
    %ubo_val = OpLoad %v4f %ubo_ptr
     %ubo_x  = OpCompositeExtract %float %ubo_val 0
   %in_uv_x  = OpCompositeExtract %float %in_uv 0
   %in_uv_y  = OpCompositeExtract %float %in_uv 1
     %uv_add = OpFAdd %v2f %in_uv %v2c
   %uv_final = OpFMul %v2f %uv_add %v2c
   %bias_val = OpFMul %float %f05 %f025
         %s0 = OpLoad %si %tex
    %tex_col = OpImageSampleImplicitLod %v4f %s0 %uv_final Bias %bias_val
   %tex_expl = OpImageSampleExplicitLod %v4f %s0 %uv_final Lod %f0
   %tex_shuf = OpVectorShuffle %v4f %tex_col %tex_expl 0 1 2 7
      %tex_r = OpCompositeExtract %float %tex_shuf 0
    %norm_sq = OpDot %float %in_norm %in_norm
   %norm_eps = OpFAdd %float %norm_sq %feps
   %norm_rsq = OpExtInst %float %glsl InverseSqrt %norm_eps
  %norm_unit = OpVectorTimesScalar %v3f %in_norm %norm_rsq
      %ndotl = OpDot %float %norm_unit %v3l
    %ndotl_c = OpExtInst %float %glsl FClamp %ndotl %f0 %f1
    %lit_mul = OpFMul %float %tex_r %ndotl_c
    %lit_fma = OpExtInst %float %glsl Fma %lit_mul %ubo_x %f025
    %lit_pow = OpExtInst %float %glsl Pow %lit_fma %f2
    %lit_mix = OpExtInst %float %glsl FMix %lit_pow %lit_fma %f05
%already_rel = OpFAdd %float %lit_mix %f025
      %fc_ld = OpLoad %v4f %gl_FragCoord
    %fc_math = OpFMul %v4f %fc_ld %v4c1
      %fc_uv = OpVectorShuffle %v2f %fc_math %fc_math 0 1
     %fc_col = OpImageSampleImplicitLod %v4f %s0 %fc_uv
 %fc_col_lit = OpFMul %v4f %fc_col %tex_shuf
         %sd = OpLoad %si %dtex
 %depth_samp = OpImageSampleExplicitLod %v4f %sd %fc_uv Lod %f0
    %depth_x = OpCompositeExtract %float %depth_samp 0
      %fc_z  = OpCompositeExtract %float %fc_math 2
%depth_recon = OpFAdd %float %depth_x %fc_z
 %dref_coord = OpFAdd %v2f %in_uv %v2c
   %dref_val = OpFSub %float %in_uv_x %f025
         %ss = OpLoad %ssi %stex
   %dref_res = OpImageSampleDrefImplicitLod %float %ss %dref_coord %dref_val
   %dref_lit = OpFMul %float %already_rel %dref_res
%fdepth_math = OpFMul %float %in_uv_y %f05
               OpStore %gl_FragDepth %fdepth_math
     %bc_src = OpFAdd %float %in_uv_x %f05
       %bc_u = OpBitcast %uint %bc_src
       %bc_f = OpBitcast %float %bc_u
   %bc_after = OpFMul %float %bc_f %lit_mul
   %conv_src = OpFMul %float %in_uv_y %f2
     %conv_u = OpConvertFToU %uint %conv_src
     %conv_f = OpConvertUToF %float %conv_u
    %big_mul = OpFMul %float %in_uv_x %fbig
    %big_add = OpFAdd %float %big_mul %f1
  %big_clamp = OpExtInst %float %glsl FClamp %big_add %f0 %f1
  %big_after = OpFMul %float %big_clamp %tex_r
     %nc_mul = OpFMul %float %in_uv_x %f05
      %nc_op = OpFAdd %float %nc_mul %f025
    %inv_mul = OpFMul %float %in_uv_y %f05
     %inv_op = OpFAdd %float %inv_mul %f025
               OpStore %out_inv %inv_op
   %ssbo_val = OpFMul %v4f %ubo_val %v4c1
   %ssbo_ptr = OpAccessChain %pssbof %ssbo %i0
               OpStore %ssbo_ptr %ssbo_val
    %img_val = OpFAdd %v4f %ubo_val %v4c1
        %wi  = OpLoad %rimg %wimg
               OpImageWrite %wi %i00 %img_val
  %deriv_src = OpFMul %float %in_uv_x %f2
   %deriv_dx = OpDPdx %float %deriv_src
   %kill_src = OpFSub %float %in_uv_y %f025
   %kill_cmp = OpFOrdLessThan %bool %kill_src %f0
               OpSelectionMerge %l_cont None
               OpBranchConditional %kill_cmp %l_kill %l_cont
     %l_kill = OpLabel
               OpKill
     %l_cont = OpLabel
    %sel_cmp = OpFOrdGreaterThan %bool %ndotl_c %f05
    %lit_sel = OpSelect %float %sel_cmp %dref_lit %bc_after
               OpBranch %l_end
      %l_end = OpLabel
    %lit_phi = OpPhi %float %lit_sel %l_cont
    %fc_col0 = OpCompositeExtract %float %fc_col_lit 0
    %mix_end = OpFAdd %float %lit_phi %big_after
    %lit_out = OpCompositeConstruct %v4f %mix_end %fc_col0 %lit_fma %f1
               OpStore %out_col %lit_out
               OpReturn
               OpFunctionEnd
'''


VERTEX_SHADER = '''
               OpCapability Shader
               OpMemoryModel Logical GLSL450
               OpEntryPoint Vertex %main "main" %in0 %out0
               OpDecorate %in0 Location 0
               OpDecorate %out0 Location 0
       %void = OpTypeVoid
         %fn = OpTypeFunction %void
      %float = OpTypeFloat 32
        %v4f = OpTypeVector %float 4
       %pin  = OpTypePointer Input %v4f
       %pout = OpTypePointer Output %v4f
        %in0 = OpVariable %pin Input
       %out0 = OpVariable %pout Output
       %main = OpFunction %void None %fn
         %l0 = OpLabel
          %a = OpLoad %v4f %in0
          %b = OpFAdd %v4f %a %a
               OpStore %out0 %b
               OpReturn
               OpFunctionEnd
'''

COMPUTE_SHADER = '''
               OpCapability Shader
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
       %void = OpTypeVoid
         %fn = OpTypeFunction %void
      %float = OpTypeFloat 32
         %f1 = OpConstant %float 1.0
       %main = OpFunction %void None %fn
         %l0 = OpLabel
          %a = OpFAdd %float %f1 %f1
               OpReturn
               OpFunctionEnd
'''

NO_ANNOT_FRAG = '''
               OpCapability Shader
               OpMemoryModel Logical GLSL450
               OpEntryPoint Fragment %main "main"
               OpExecutionMode %main OriginUpperLeft
       %void = OpTypeVoid
         %fn = OpTypeFunction %void
      %float = OpTypeFloat 32
         %f1 = OpConstant %float 1.0
         %f2 = OpConstant %float 2.0
       %main = OpFunction %void None %fn
         %l0 = OpLabel
          %a = OpFMul %float %f1 %f2
          %b = OpFAdd %float %a %f1
               OpReturn
               OpFunctionEnd
'''

NAN_ZERO_FRAG = '''
               OpCapability Shader
               OpMemoryModel Logical GLSL450
               OpEntryPoint Fragment %main "main" %in0 %out0
               OpExecutionMode %main OriginUpperLeft
               OpDecorate %in0 Location 0
               OpDecorate %out0 Location 0
       %void = OpTypeVoid
         %fn = OpTypeFunction %void
      %float = OpTypeFloat 32
        %int = OpTypeInt 32 1
        %v4f = OpTypeVector %float 4
       %pin  = OpTypePointer Input %v4f
       %pout = OpTypePointer Output %v4f
      %pout1 = OpTypePointer Output %float
         %i0 = OpConstant %int 0
         %i1 = OpConstant %int 1
         %i2 = OpConstant %int 2
         %i3 = OpConstant %int 3
        %f05 = OpConstant %float 0.5
        %in0 = OpVariable %pin Input
       %out0 = OpVariable %pout Output
       %main = OpFunction %void None %fn
         %l0 = OpLabel
          %v = OpLoad %v4f %in0
         %vx = OpCompositeExtract %float %v 0
         %vy = OpCompositeExtract %float %v 1
         %vz = OpCompositeExtract %float %v 2
         %va = OpCompositeExtract %float %v 3
         %r0 = OpFMul %float %vx %f05
         %g0 = OpFMul %float %vy %f05
         %b0 = OpFMul %float %vz %f05
         %a0 = OpFMul %float %va %f05
         %pr = OpAccessChain %pout1 %out0 %i0
         %pg = OpAccessChain %pout1 %out0 %i1
         %pb = OpAccessChain %pout1 %out0 %i2
         %pa = OpAccessChain %pout1 %out0 %i3
               OpStore %pr %r0
               OpStore %pg %g0
               OpStore %pb %b0
               OpStore %pa %a0
               OpReturn
               OpFunctionEnd
'''


def build_maxwell_pbr_ps():
    """Realistic Maxwell (SM50) PBR lighting fragment shader: perspective UV + normal, 2D albedo sample, normalize, N.L, diffuse+ambient."""
    PT = 7
    ffma = lambda d, a, b, c: 0x5980000000000000 | (c << 39) | (b << 20) | (PT << 16) | (a << 8) | d
    fmul_r = lambda d, a, b: 0x5c68000000000000 | (b << 20) | (PT << 16) | (a << 8) | d
    fadd_r = lambda d, a, b: 0x5c58000000000000 | (b << 20) | (PT << 16) | (a << 8) | d
    fmul_c = lambda d, a, bank, off: 0x4c68000000000000 | (bank << 34) | ((off >> 2) << 20) | (PT << 16) | (a << 8) | d
    fadd_c = lambda d, a, bank, off: 0x4c58000000000000 | (bank << 34) | ((off >> 2) << 20) | (PT << 16) | (a << 8) | d
    tex2d = lambda d, a, off: 0xc000000000000000 | ((off >> 2) << 36) | (0xf << 31) | (2 << 28) | (PT << 16) | (a << 8) | d
    mufu_rsq = lambda d, a: 0x5080000000000000 | (5 << 20) | (PT << 16) | (a << 8) | d

    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    header[0x18 + 0] = 0xaa  # loc0 perspective
    header[0x18 + 1] = 0xaa  # loc1 perspective
    struct.pack_into('<I', header, 18 * 4, 0xf)  # RT0 RGBA
    body = [
        mx_fix.maxwell_ipa(10, 0x7c),
        mx_fix.maxwell_mufu_rcp(10, 10),
        mx_fix.maxwell_ipa(12, 0x80, rb=10, op=1),
        mx_fix.maxwell_ipa(13, 0x84, rb=10, op=1),
        mx_fix.maxwell_ipa(14, 0x90, rb=10, op=1),
        mx_fix.maxwell_ipa(15, 0x94, rb=10, op=1),
        mx_fix.maxwell_ipa(16, 0x98, rb=10, op=1),
        tex2d(20, 12, 0x20),
        fmul_r(24, 14, 14),
        ffma(24, 15, 15, 24),
        ffma(24, 16, 16, 24),
        mufu_rsq(24, 24),
        fmul_r(14, 14, 24),
        fmul_r(15, 15, 24),
        fmul_r(16, 16, 24),
        fmul_c(25, 14, 3, 0),
        fmul_c(26, 15, 3, 4),
        fadd_r(25, 25, 26),
        fmul_c(26, 16, 3, 8),
        fadd_r(25, 25, 26),
        fmul_r(0, 20, 25), fmul_c(0, 0, 3, 16), fadd_c(0, 0, 3, 32),
        fmul_r(1, 21, 25), fmul_c(1, 1, 3, 20), fadd_c(1, 1, 3, 36),
        fmul_r(2, 22, 25), fmul_c(2, 2, 3, 24), fadd_c(2, 2, 3, 40),
        fmul_r(3, 23, 25), fadd_c(3, 3, 3, 44),
        0xe30000000007000f,
    ]
    return bytes(header) + mx_fix.maxwell_pack(body)


def build_ampere_pbr_ps():
    """Realistic Ampere (SM86) PBR lighting fragment shader: perspective UV + normal, 2D albedo sample, normalize, N.L, diffuse+ambient."""
    inst = amp_rules.inst
    alu = amp_rules.alu
    RZ, PT = 255, 7
    ipa = lambda rd, off: inst(0x326, rd=rd, fields=((64, 8, off >> 2),))
    fmul_r = lambda d, a, b: alu(0x20, d, a, b, RZ, (84, 3, 4), form=1)
    fmul_c = lambda d, a, w: alu(0x20, d, a, w, RZ, (84, 3, 4), form=5)
    fadd_r = lambda d, a, b: alu(0x21, d, a, b, RZ, form=1)
    fadd_c = lambda d, a, w: alu(0x21, d, a, w, RZ, form=5)
    ffma_r = lambda d, a, b, c: alu(0x23, d, a, b, c, form=1)
    mufu = lambda d, a, fn: inst(0x308, rd=d, fields=((32, 8, a), (74, 4, fn)))
    tex2d = lambda d, a, second: inst(0xb60, rd=d, ra=a, fields=(
        (32, 8, RZ), (64, 8, second), (40, 14, 8), (54, 5, 2), (61, 3, 1), (72, 4, 15), (81, 3, PT)))

    header = bytearray(0x80)
    struct.pack_into('<I', header, 0, 2 | (4 << 5) | (5 << 10))
    header[0x18 + 0] = 0xaa
    header[0x18 + 1] = 0xaa
    struct.pack_into('<I', header, 18 * 4, 0xf)
    code = [
        ipa(10, 0x7c),
        mufu(10, 10, 4),  # 1/w -> w
        ipa(12, 0x80), fmul_r(12, 12, 10),
        ipa(13, 0x84), fmul_r(13, 13, 10),
        ipa(14, 0x90), fmul_r(14, 14, 10),
        ipa(15, 0x94), fmul_r(15, 15, 10),
        ipa(16, 0x98), fmul_r(16, 16, 10),
        tex2d(20, 12, 22),  # R20,R21 + R22,R23 = tex2D(R12, R13)
        fmul_r(24, 14, 14),
        ffma_r(24, 15, 15, 24),
        ffma_r(24, 16, 16, 24),
        mufu(24, 24, 5),  # rsq
        fmul_r(14, 14, 24),
        fmul_r(15, 15, 24),
        fmul_r(16, 16, 24),
        fmul_c(25, 14, 0),
        fmul_c(26, 15, 1),
        fadd_r(25, 25, 26),
        fmul_c(26, 16, 2),
        fadd_r(25, 25, 26),
        fmul_r(0, 20, 25), fmul_c(0, 0, 4), fadd_c(0, 0, 8),
        fmul_r(1, 21, 25), fmul_c(1, 1, 5), fadd_c(1, 1, 9),
        fmul_r(2, 22, 25), fmul_c(2, 2, 6), fadd_c(2, 2, 10),
        fmul_r(3, 23, 25), fadd_c(3, 3, 11),
        amp_rules.EXIT,
    ]
    return bytes(header) + b''.join(code)


def build_maxwell_mixed_ps():
    """Maxwell (SM50) fragment shader mixing UV math, FragCoord screen math, FragDepth output, and PBR color ALU."""
    PT = 7
    ffma = lambda d, a, b, c: 0x5980000000000000 | (c << 39) | (b << 20) | (PT << 16) | (a << 8) | d
    fmul_r = lambda d, a, b: 0x5c68000000000000 | (b << 20) | (PT << 16) | (a << 8) | d
    fadd_r = lambda d, a, b: 0x5c58000000000000 | (b << 20) | (PT << 16) | (a << 8) | d
    fmul_c = lambda d, a, bank, off: 0x4c68000000000000 | (bank << 34) | ((off >> 2) << 20) | (PT << 16) | (a << 8) | d
    fadd_c = lambda d, a, bank, off: 0x4c58000000000000 | (bank << 34) | ((off >> 2) << 20) | (PT << 16) | (a << 8) | d
    tex2d = lambda d, a, off: 0xc000000000000000 | ((off >> 2) << 36) | (0xf << 31) | (2 << 28) | (PT << 16) | (a << 8) | d

    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    header[0x18 + 0] = 0xaa
    struct.pack_into('<I', header, 18 * 4, 0xf)  # RT0 RGBA
    struct.pack_into('<I', header, 19 * 4, 2)    # OmapDepth
    body = [
        mx_fix.maxwell_ipa(10, 0x7c),
        mx_fix.maxwell_mufu_rcp(10, 10),
        mx_fix.maxwell_ipa(12, 0x80, rb=10, op=1),
        mx_fix.maxwell_ipa(13, 0x84, rb=10, op=1),
        # UV offset/scale (MUST stay FP32 via backward taint from TEX)
        fmul_c(12, 12, 3, 0), fadd_c(12, 12, 3, 4),
        fmul_c(13, 13, 3, 8), fadd_c(13, 13, 3, 12),
        tex2d(20, 12, 0x20),
        # FragCoord.z -> FragDepth (MUST stay FP32 via both FragCoord & FragDepth)
        mx_fix.maxwell_ipa(14, 0x78),
        fmul_c(14, 14, 3, 16), fadd_c(5, 14, 3, 20),  # R5 = FragDepth (4*1 + 1)
        # Lighting ALU on color sample (MUST get RelaxedPrecision)
        ffma(0, 20, 21, 22), fmul_c(0, 0, 3, 24), fadd_c(0, 0, 3, 28),
        ffma(1, 21, 22, 23), fmul_c(1, 1, 3, 32), fadd_c(1, 1, 3, 36),
        ffma(2, 22, 23, 20), fmul_c(2, 2, 3, 40), fadd_c(2, 2, 3, 44),
        fmul_r(3, 23, 20), fadd_c(3, 3, 3, 48),
        0xe30000000007000f,
    ]
    return bytes(header) + mx_fix.maxwell_pack(body)


def build_ampere_mixed_ps():
    """Ampere (SM86) fragment shader mixing UV math, FragCoord screen math, FragDepth output, and PBR color ALU."""
    inst = amp_rules.inst
    alu = amp_rules.alu
    RZ, PT = 255, 7
    ipa = lambda rd, off: inst(0x326, rd=rd, fields=((64, 8, off >> 2),))
    fmul_r = lambda d, a, b: alu(0x20, d, a, b, RZ, (84, 3, 4), form=1)
    fmul_c = lambda d, a, w: alu(0x20, d, a, w, RZ, (84, 3, 4), form=5)
    fadd_c = lambda d, a, w: alu(0x21, d, a, w, RZ, form=5)
    ffma_r = lambda d, a, b, c: alu(0x23, d, a, b, c, form=1)
    mufu = lambda d, a, fn: inst(0x308, rd=d, fields=((32, 8, a), (74, 4, fn)))
    tex2d = lambda d, a, second: inst(0xb60, rd=d, ra=a, fields=(
        (32, 8, RZ), (64, 8, second), (40, 14, 8), (54, 5, 2), (61, 3, 1), (72, 4, 15), (81, 3, PT)))

    header = bytearray(0x80)
    struct.pack_into('<I', header, 0, 2 | (4 << 5) | (5 << 10))
    header[0x18 + 0] = 0xaa
    struct.pack_into('<I', header, 18 * 4, 0xf)
    struct.pack_into('<I', header, 19 * 4, 2)
    code = [
        ipa(10, 0x7c), mufu(10, 10, 4),
        ipa(12, 0x80), fmul_r(12, 12, 10),
        ipa(13, 0x84), fmul_r(13, 13, 10),
        fmul_c(12, 12, 0), fadd_c(12, 12, 1),
        fmul_c(13, 13, 2), fadd_c(13, 13, 3),
        tex2d(20, 12, 22),
        ipa(14, 0x78),
        fmul_c(14, 14, 4), fadd_c(5, 14, 5),
        ffma_r(0, 20, 21, 22), fmul_c(0, 0, 6), fadd_c(0, 0, 7),
        ffma_r(1, 21, 22, 23), fmul_c(1, 1, 8), fadd_c(1, 1, 9),
        ffma_r(2, 22, 23, 20), fmul_c(2, 2, 10), fadd_c(2, 2, 11),
        fmul_r(3, 23, 20), fadd_c(3, 3, 12),
        amp_rules.EXIT,
    ]
    return bytes(header) + b''.join(code)


@unittest.skipUnless(shutil.which('spirv-as') and shutil.which('spirv-val') and shutil.which('clang'), 'needs SPIRV-Tools and clang')
class FragmentFP16Test(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='vk_fs_fp16_')
        d = Path(cls.tmp.name)
        (d / 'harness.c').write_text(HARNESS_C)
        # ASan + UBSan build with -Wall -Wextra -Werror
        subprocess.run([
            'clang', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
            '-fsanitize=address,undefined', f'-I{VKA}',
            '-o', str(d / 'harness_asan'), str(d / 'harness.c'), str(VKA / 'vka_spvpatch.c'),
        ], check=True)
        # Optimized -O2 build for realistic pass latency benchmarking
        subprocess.run([
            'clang', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
            f'-I{VKA}',
            '-o', str(d / 'harness_opt'), str(d / 'harness.c'), str(VKA / 'vka_spvpatch.c'),
        ], check=True)
        cls.asan = d / 'harness_asan'
        cls.opt = d / 'harness_opt'

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def assemble(self, text, env='vulkan1.1', name='mod'):
        d = Path(self.tmp.name)
        s = d / f'{name}_{env}.spvasm'
        o = d / f'{name}_{env}.spv'
        s.write_text(text)
        subprocess.run(['spirv-as', '--target-env', env, str(s), '-o', str(o)], check=True)
        subprocess.run(['spirv-val', '--target-env', env, str(o)], check=True)
        return o

    def run_fp16(self, in_spv, mode=1, env='vulkan1.1'):
        out_spv = in_spv.with_name(in_spv.stem + f'_m{mode}_out.spv')
        out_spv.unlink(missing_ok=True)
        r = subprocess.run([str(self.asan), 'run', str(in_spv), str(out_spv), str(mode)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        ndec = int(r.stdout.strip())
        if ndec > 0:
            v = subprocess.run(['spirv-val', '--target-env', env, str(out_spv)], capture_output=True, text=True)
            self.assertEqual(v.returncode, 0, f'spirv-val ({env}) failed:\n' + v.stdout + v.stderr)
            return ndec, out_spv.read_bytes()
        return 0, None

    def test_synthetic_safety_and_coverage(self):
        for env, v14 in (('vulkan1.1', False), ('vulkan1.3', True)):
            with self.subTest(env=env):
                spv_path = self.assemble(synthetic_fragment(v14=v14), env=env, name='syn')
                ndec1, out1 = self.run_fp16(spv_path, mode=1, env=env)
                self.assertGreater(ndec1, 15)
                relaxed1, counts1, _, _, _ = parse_spv_stats(out1)
                names = named_ids(out1)

                # Zero duplicate RelaxedPrecision decorations (including already_rel)
                for nid, cnt in counts1.items():
                    self.assertEqual(cnt, 1, f'duplicate RelaxedPrecision on id {nid}')

                # MUST get RelaxedPrecision in mode 1 (ALU & pure-FP16 glue; texture samples stay FP32 in mode 1)
                must_fp16 = [
                    'norm_sq', 'norm_unit', 'ndotl', 'ndotl_c',
                    'lit_mul', 'lit_fma', 'lit_pow', 'lit_mix', 'already_rel',
                    'fc_col_lit', 'dref_lit', 'bc_after', 'big_after',
                    'lit_sel', 'lit_phi', 'lit_out',
                ]
                for sym in must_fp16:
                    self.assertIn(names[sym], relaxed1, f'{env} mode 1: expected {sym} (%{names[sym]}) to be RelaxedPrecision')

                # MUST stay strictly FP32 in mode 1 (including texture fetches so R32F/D32F reads never quantize)
                must_fp32_m1 = [
                    'tex_col', 'tex_expl', 'fc_col',
                    'uv_add', 'uv_final', 'bias_val',
                    'in_norm', 'in_flat', 'in_nopersp', 'ubo_val',
                    'norm_eps', 'norm_rsq',
                    'fc_ld', 'fc_math', 'fc_uv',
                    'depth_samp', 'depth_x', 'depth_recon',
                    'dref_coord', 'dref_val', 'dref_res',
                    'fdepth_math',
                    'bc_src', 'bc_u', 'bc_f',
                    'conv_src', 'conv_u', 'conv_f',
                    'big_mul', 'big_add', 'big_clamp',
                    'nc_mul', 'nc_op',
                    'inv_mul', 'inv_op',
                    'ssbo_val', 'img_val',
                    'deriv_src', 'deriv_dx',
                    'kill_src',
                ]
                for sym in must_fp32_m1:
                    self.assertNotIn(names[sym], relaxed1, f'{env} mode 1: {sym} (%{names[sym]}) MUST stay FP32')

                # Mode 2 (aggressive): smooth Input load (in_norm) and vec4 color texture fetches now get RelaxedPrecision;
                # Flat, NoPerspective, Uniform, depth samples, and all hard-tainted ops stay FP32
                ndec2, out2 = self.run_fp16(spv_path, mode=2, env=env)
                self.assertGreater(ndec2, ndec1)
                relaxed2, counts2, _, _, _ = parse_spv_stats(out2)
                for nid, cnt in counts2.items():
                    self.assertEqual(cnt, 1, f'duplicate RelaxedPrecision on id {nid}')
                for sym in ('in_norm', 'tex_col', 'tex_expl', 'fc_col'):
                    self.assertIn(names[sym], relaxed2)
                for sym in must_fp32_m1:
                    if sym in ('in_norm', 'tex_col', 'tex_expl', 'fc_col'):
                        continue
                    self.assertNotIn(names[sym], relaxed2, f'{env} mode 2: {sym} (%{names[sym]}) MUST stay FP32')

    def test_non_fragment_stages_and_mode_zero(self):
        vs = self.assemble(VERTEX_SHADER, env='vulkan1.1', name='vs')
        cs = self.assemble(COMPUTE_SHADER, env='vulkan1.1', name='cs')
        fs = self.assemble(NO_ANNOT_FRAG, env='vulkan1.1', name='noannot')
        self.assertEqual(self.run_fp16(vs, mode=1)[0], 0)
        self.assertEqual(self.run_fp16(vs, mode=2)[0], 0)
        self.assertEqual(self.run_fp16(cs, mode=1)[0], 0)
        self.assertEqual(self.run_fp16(cs, mode=2)[0], 0)
        self.assertEqual(self.run_fp16(fs, mode=0)[0], 0)

    def test_no_existing_annotations_section(self):
        for env in ('vulkan1.1', 'vulkan1.3'):
            fs = self.assemble(NO_ANNOT_FRAG, env=env, name='noannot')
            ndec, out = self.run_fp16(fs, mode=1, env=env)
            self.assertEqual(ndec, 2)
            relaxed, _, alu_ids, _, _ = parse_spv_stats(out)
            self.assertEqual(relaxed, alu_ids)

    def test_interaction_with_fout_finite(self):
        for env in ('vulkan1.1', 'vulkan1.3'):
            fs = self.assemble(NAN_ZERO_FRAG, env=env, name='nanzero')
            out_spv = fs.with_name(fs.stem + '_combined.spv')
            r = subprocess.run([str(self.asan), 'nan_then_fp16', str(fs), str(out_spv), '1'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            sites, ndec = map(int, r.stdout.strip().split())
            self.assertEqual(sites, 3)   # R, G, B stores guarded under alpha == 0
            self.assertGreaterEqual(ndec, 7)  # 4 OpFMul + 3 OpSelect from fout_finite
            v = subprocess.run(['spirv-val', '--target-env', env, str(out_spv)], capture_output=True, text=True)
            self.assertEqual(v.returncode, 0, v.stdout + v.stderr)
            relaxed, _, alu_ids, _, id_op = parse_spv_stats(out_spv.read_bytes())
            self.assertTrue(alu_ids.issubset(relaxed))
            for rid in relaxed:
                self.assertNotIn(id_op.get(rid), (156, 157), 'OpIsNan/OpIsInf must never be decorated')

    @unittest.skipUnless(XLATE.is_file(), 'requires dmsh_xlate_bin/dmsh_xlate')
    def test_real_maxwell_and_ampere_shaders_and_latency(self):
        d = Path(self.tmp.name)
        shaders = {
            'maxwell_pbr':   ('sm50', build_maxwell_pbr_ps(),   {'8': '2d'}, 90.0, 100.0),
            'ampere_pbr':    ('sm86', build_ampere_pbr_ps(),    {'8': '2d'}, 90.0, 100.0),
            'maxwell_mixed': ('sm50', build_maxwell_mixed_ps(), {'8': '2d'}, 55.0,  75.0),
            'ampere_mixed':  ('sm86', build_ampere_mixed_ps(),  {'8': '2d'}, 55.0,  75.0),
        }
        jobs = []
        for key, (arch, code, tex, _, _) in shaders.items():
            (d / f'{key}.bin').write_bytes(code)
            jobs.append(dict(key=key, stage='ps', arch=arch, code=str(d / f'{key}.bin'),
                             tex=tex, img={}, attr={}, fout={'0': 'float'}, debug=False, reduced=True))
        (d / 'jobs.json').write_text(json.dumps(jobs))
        r = subprocess.run([str(XLATE), str(d / 'jobs.json'), str(d)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

        for key, (_, _, _, lo_pct, hi_pct) in shaders.items():
            raw_path = d / f'{key}.spv'
            self.assertTrue(raw_path.is_file())
            # Also produce promoted SSA form matching vk_android_build.py's library output
            m = spv_mod.Module(raw_path.read_bytes())
            spv_mod.promote_locals(m)
            ssa_path = d / f'{key}_ssa.spv'
            ssa_path.write_bytes(m.data())

            for label, path in ((key, raw_path), (f'{key}_ssa', ssa_path)):
                for env in ('vulkan1.1', 'vulkan1.3'):
                    subprocess.run(['spirv-val', '--target-env', env, str(path)], check=True)
                ndec, out = self.run_fp16(path, mode=1, env='vulkan1.1')
                self.assertGreater(ndec, 0, f'{label}: expected RelaxedPrecision decorations')
                out_path = path.with_name(path.stem + '_m1_out.spv')
                # Validate under both vulkan1.1 and vulkan1.3
                for env in ('vulkan1.1', 'vulkan1.3'):
                    v = subprocess.run(['spirv-val', '--target-env', env, str(out_path)], capture_output=True, text=True)
                    self.assertEqual(v.returncode, 0, f'{label} ({env}): ' + v.stdout + v.stderr)

                relaxed, counts, alu_ids, sample_ids, _ = parse_spv_stats(out)
                self.assertTrue(all(c == 1 for c in counts.values()))
                alu_hit = len(alu_ids & relaxed)
                samp_hit = len(sample_ids & relaxed)
                alu_pct = 100.0 * alu_hit / len(alu_ids) if alu_ids else 0.0
                self.assertGreaterEqual(alu_pct, lo_pct, f'{label}: low FP16 ALU coverage {alu_hit}/{len(alu_ids)} ({alu_pct:.1f}%)')
                self.assertLessEqual(alu_pct, hi_pct, f'{label}: unexpected FP16 taint leak {alu_hit}/{len(alu_ids)} ({alu_pct:.1f}%)')
                self.assertEqual(samp_hit, 0, f'{label}: mode 1 must keep texture fetches FP32')

                # Latency benchmark (must be < 0.05 ms per shader)
                b = subprocess.run([str(self.opt), 'bench', str(path), '1', '2000'], capture_output=True, text=True, check=True)
                ms = float(b.stdout.strip().split()[0])
                self.assertLess(ms, 0.05, f'{label}: pass latency {ms:.4f} ms >= 0.05 ms')


if __name__ == '__main__':
    unittest.main()
