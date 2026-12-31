"""The replay's compute subgroup plan. Run with python3 test_vk_compute_lanes.py. With SWIFTSHADER set to the path of a four-lane software driver
the exact same modules also run on that device (set VULKAN_INCLUDE or ANDROID_NDK_HOME for the headers). By default no driver is loaded.
Every invocation writes one word of a single storage buffer."""
import functools
import hashlib
import math
import operator
from tools.parts import take
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import spv_mesh_run as spv  # noqa: E402
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


def section(s, start, end):
    i = s.index(start)
    return s[i:s.index(end, i)]


def build(d):
    shader, pso = ((VK / f'vka_{name}.c').read_text() for name in ('shader', 'pso'))
    (d / 'plan.inc').write_text(section(shader, 'static uint32_t g_sg_pin', 'static uint32_t cs_bytes') +
                                section(shader, 'static uint64_t g_one_env', '// ---------- Modules only') +
                                section(shader, 'static void prep_words(', '// Profile fs_nan_zero'))
    (d / 'compile.inc').write_text(take('runtime/vulkan/vka_pso.c', 'cs_result cs_compile'))
    (d / 'module.inc').write_text(section(shader, 'static VkShaderModule spv_module_(', '// An instanced variant'))
    exe = d / 'compute'
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', '-Wno-unused-function', '-pthread', *INCLUDES, '-I', VK, '-I', d,
                    Path(__file__).resolve().parents[2] / 'runtime/vulkan/tests/vk_compute_lanes.c', *(VK / f'vka_memu_{x}.c' for x in ('spv', 'pair', 'lanes', 'many')), VK / 'vka_compute_lanes.c', *VK.glob('vka_spv*.c'), '-o', exe], check=True)
    return exe


def build_device(d):
    exe = d / 'dispatch'
    includes = [Path(os.environ['VULKAN_INCLUDE'])] if 'VULKAN_INCLUDE' in os.environ else []
    if 'ANDROID_NDK_HOME' in os.environ:
        includes.extend(Path(os.environ['ANDROID_NDK_HOME']).glob('toolchains/llvm/prebuilt/*/sysroot/usr/include'))
    includes.append(HERE.parents[1] / 'third_party/vulkan-headers/include')
    for inc in includes:
        if (inc / 'vulkan/vulkan_core.h').exists():
            for name in ('vulkan', 'vk_video'):  # leave the system headers to the host
                (d / name).symlink_to(inc / name)
            break
    subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', *INCLUDES, '-I', d, Path(__file__).resolve().parents[2] / 'runtime/vulkan/tests/vk_compute_run.c', '-ldl', '-o', exe], check=True)
    return exe


def checked(data):
    p = subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', '-'], input=data, capture_output=True)
    if p.returncode:
        raise AssertionError((p.stdout + p.stderr).decode())
    return spv.Module(subprocess.check_output(['spirv-dis', '--raw-id', '-'], input=data).decode())


def assemble(asm, version='spv1.3'):
    data = subprocess.check_output(['spirv-as', '--target-env', version, '-o', '-', '-'], input=asm.encode())
    checked(data)
    return data


M = 0xffffffff
REDUCE = {'sum': ('IAdd', 0), 'min': ('UMin', M), 'max': ('UMax', 0), 'or': ('BitwiseOr', 0),
          'and': ('BitwiseAnd', M), 'xor': ('BitwiseXor', 0), 'smin': ('SMin', 0x7fffffff), 'smax': ('SMax', 0x80000000)}
EXTRA = {'fsum': 'FAdd', 'mul': 'IMul', 'fmul': 'FMul', 'fmin': 'FMin', 'fmax': 'FMax',
         'land': 'LogicalAnd', 'lor': 'LogicalOr', 'lxor': 'LogicalXor'}
SIZES = (32, 64, 256, 1024)


def shader(case, n, width=64, *, shared=0, lid=True, version='spv1.3', cluster=0):
    # Both the translator's split-half form (two reductions with the other half made neutral) and the simpler 32-lane form.
    sx, sy, sz = dims(n)
    constants = {0, 1, 2, 3, 4, 5, 7, 8, 9, 13, 15, 16, 17, 31, 32, 96, 237, 264, 0x9e3779b9, 0xffffffe0, 0x80000000, 0x7fffffff, M, sx, sx * sy, shared, cluster}
    if case == 'spill': constants.add(0x148)
    const = '\n'.join(f'%c{i} = OpConstant %u {i}' for i in sorted(constants))
    storage = f'''%a = OpTypeArray %u %c{shared}
%pa = OpTypePointer Workgroup %a
%shared = OpVariable %pa Workgroup''' if shared else ''
    helper = ''
    local = '%i = OpLoad %u %local' if lid else f'''%xyz = OpLoad %v3 %local
%x = OpCompositeExtract %u %xyz 0
%y = OpCompositeExtract %u %xyz 1
%off = OpIMul %u %y %c{sx}
%z = OpCompositeExtract %u %xyz 2
%zo = OpIMul %u %z %c{sx * sy}
%xy = OpIAdd %u %x %off
%i = OpIAdd %u %xy %zo'''
    if case in REDUCE:
        name, none = REDUCE[case]
        v = '%pattern' if case in ('or', 'and') else '%v'
        if cluster:
            code = f'%r = OpGroupNonUniform{name} %u %c3 ClusteredReduce {v} %c{cluster}'
        elif width == 32:
            code = f'%r = OpGroupNonUniform{name} %u %c3 Reduce {v}'
        else:
            code = f'''
%lo = OpSelect %u %high %c{none} {v}
%a0 = OpGroupNonUniform{name} %u %c3 Reduce %lo
%hi = OpSelect %u %high {v} %c{none}
%a1 = OpGroupNonUniform{name} %u %c3 Reduce %hi
%r = OpSelect %u %high %a1 %a0'''
    elif case in EXTRA:
        op = EXTRA[case]
        operand = '%prod' if case == 'fmul' else '%number' if case.startswith('f') else '%odd' if case == 'mul' else '%hit'
        ty = '%f' if case.startswith('f') else '%u' if case == 'mul' else '%b'
        operands = f'ClusteredReduce {operand} %c{cluster}' if cluster else 'Reduce ' + operand
        code = f'''%odd = OpBitwiseOr %u %v %c1
%same = OpIEqual %b %group %lane
%whole = OpIEqual %b %group %c0
%hit = OpLogicalOr %b %same %whole
%factor = OpSelect %u %same %c3 %c1
%prod = OpConvertUToF %f %factor
%number = OpConvertUToF %f %vsmall
%fold = OpGroupNonUniform{op} {ty} %c3 {operands}
'''
        code += '%r = OpSelect %u %fold %c1 %c0' if ty == '%b' else '%r = OpCopyObject %u %fold' if ty == '%u' else '%r = OpBitcast %u %fold'
    elif case in ('vote', 'voteonly', 'wideindex', 'shortindex'):
        code = '''%k = OpBitwiseAnd %u %group %c15
%limit = OpIAdd %u %k %c3
%p = OpULessThan %b %lane %limit
%ballot = OpGroupNonUniformBallot %v4 %c3 %p
%lo = OpCompositeExtract %u %ballot 0
%belowp = OpAccessChain %pi %lt %c0
%below = OpLoad %u %belowp'''
        if width == 64:
            code += '''
%second = OpGroupNonUniformBallot %v4 %c3 %p
%hi = OpCompositeExtract %u %second 1
%mask = OpSelect %u %high %hi %lo
%above = OpLoad %v4 %lt
%belowhi = OpCompositeExtract %u %above 1
%before = OpSelect %u %high %belowhi %below'''
        else:
            code += '''
%mask = OpCopyObject %u %lo
%before = OpCopyObject %u %below'''
        code += '''
%count = OpBitCount %u %mask
%prev = OpBitwiseAnd %u %mask %before
%rank = OpBitCount %u %prev
%bits = OpShiftLeftLogical %u %count %c8
%summary = OpBitwiseOr %u %bits %rank'''
        code += ('\n%r = OpCopyObject %u %summary' if case == 'voteonly' else '''
%other = OpGroupNonUniformShuffle %u %c3 %v %index
%r = OpBitwiseXor %u %other %summary''')
    elif case == 'loopbar':
        code = BODIES['loop'].replace('%j %limit', '%j %c3').replace('%old =', 'OpControlBarrier %c2 %c2 %c264\n%old =')
    elif case in ('FMin', 'FMax'):
        code = f'''%bits = OpSelect %u %left %c0 %c2147483648
%num = OpBitcast %f %bits
%fold = OpGroupNonUniform{case} %f %c3 Reduce %num
%r = OpBitcast %u %fold'''
    elif case == 'wideballot':
        code = '''%votes = OpGroupNonUniformBallot %wide %c3 %left
%r = OpGroupNonUniformShuffle %u %c3 %v %index'''
    elif case == 'signed':
        code = BODIES['index']
    elif case in ('header', 'headerbar'):
        # A loop header executes once each turn. Its exchange precedes the merge instruction.
        row = '%old = OpLoad %u %tmp\n%other = OpGroupNonUniformShuffleXor %u %c3 %old %c17\n'
        barrier = 'OpControlBarrier %c2 %c2 %c264\n' if case == 'headerbar' else ''
        code = BODIES['loop'].replace(row, '').replace('OpLoopMerge', row + barrier + 'OpLoopMerge')
    elif case in ('functions', 'returning', 'inline'):
        helper = RETURNING if case == 'returning' else HELPER
        code = BODIES[case]
    else:
        code = BODIES[case]
    interface = ' %buf' + (' %shared' if shared else '') if version != 'spv1.3' else ''
    asm = f'''OpCapability Shader
OpCapability GroupNonUniform
OpCapability GroupNonUniformArithmetic
OpCapability GroupNonUniformClustered
OpCapability GroupNonUniformVote
OpCapability GroupNonUniformBallot
OpCapability GroupNonUniformShuffle
OpCapability GroupNonUniformShuffleRelative
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main" %local %sub %lt{interface}
OpExecutionMode %main LocalSize {sx} {sy} {sz}
OpDecorate %sub BuiltIn SubgroupLocalInvocationId
OpDecorate %lt BuiltIn SubgroupLtMask
OpDecorate %local BuiltIn LocalInvocation{'Index' if lid else 'Id'}
OpDecorate %words ArrayStride 4
OpMemberDecorate %block 0 Offset 0
OpDecorate %block Block
OpDecorate %buf DescriptorSet 0
OpDecorate %buf Binding 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%b = OpTypeBool
%u = OpTypeInt 32 0
%f = OpTypeFloat 32
%fn1 = OpTypeFunction %u %u
%v3 = OpTypeVector %u 3
%v4 = OpTypeVector %u 4
%pi = OpTypePointer Input %u
%pi3 = OpTypePointer Input %v3
%pi4 = OpTypePointer Input %v4
%pf = OpTypePointer Function %u
%pw = OpTypePointer Workgroup %u
%words = OpTypeRuntimeArray %u
%block = OpTypeStruct %words
%pbuf = OpTypePointer StorageBuffer %block
%po = OpTypePointer StorageBuffer %u
%buf = OpVariable %pbuf StorageBuffer
%sub = OpVariable %pi Input
%lt = OpVariable %pi4 Input
%local = OpVariable {'%pi' if lid else '%pi3'} Input
{const}
{storage}
%main = OpFunction %void None %fn
%entry = OpLabel
%tmp = OpVariable %pf Function
%counter = OpVariable %pf Function
{local}
%raw = OpLoad %u %sub
%lane = OpBitwiseAnd %u %raw %c31
%half = OpBitwiseAnd %u %raw %c32
%high = OpINotEqual %b %half %c0
%seg = OpBitwiseAnd %u %raw %c96
%group = OpShiftRightLogical %u %i %c5
%start = OpShiftLeftLogical %u %group %c16
%lowbit = OpBitwiseAnd %u %lane %c7
%bit = OpShiftLeftLogical %u %c1 %lowbit
%pattern = OpBitwiseOr %u %start %bit
%mul = OpIMul %u %i %c{0x9e3779b9}
%v = OpIAdd %u %mul %c17
%vsmall = OpBitwiseXor %u %i %c17
%target = OpBitwiseXor %u %lane %c17
%idx = OpBitwiseOr %u %seg %target
%rev = OpISub %u %c31 %lane
%index = OpBitwiseOr %u %seg %rev
%left = OpULessThan %b %lane %c16
{code}
%out = OpAccessChain %po %buf %c0 %i
OpStore %out %r
OpReturn
OpFunctionEnd
{helper}
'''
    if case in ('wideindex', 'shortindex', 'wideballot'):
        bits = 16 if case == 'shortindex' else 64
        asm = asm.replace('OpCapability Shader', f'OpCapability Shader\nOpCapability Int{bits}')
        asm = asm.replace('%f = OpTypeFloat', f'%ui = OpTypeInt {bits} 0\n%wide = OpTypeVector %ui 4\n%f = OpTypeFloat')
        asm = asm.replace('%belowp = OpAccessChain %pi %lt %c0', '%k0 = OpUConvert %ui %half\n%belowp = OpAccessChain %pi %lt %k0')
        asm = asm.replace('%count = OpBitCount %u %mask', '%n = OpGroupNonUniformBallotBitCount %ui %c3 Reduce %ballot\n%count = OpUConvert %u %n')
        asm = asm.replace('%other = OpGroupNonUniformShuffle %u %c3 %v %index',
                          '%from = OpUConvert %ui %index\n%other = OpGroupNonUniformShuffle %u %c3 %v %from')
    if case == 'signed':
        asm = asm.replace('%pi = OpTypePointer', '%s = OpTypeInt 32 1\n%ps = OpTypePointer Input %s\n%pi = OpTypePointer')
        asm = asm.replace('%local = OpVariable %pi', '%local = OpVariable %ps')
        asm = asm.replace('%i = OpLoad %u %local', '%ii = OpLoad %s %local\n%i = OpBitcast %u %ii')
    if case == 'bare':
        asm = asm.replace(' %sub %lt', '').replace('%raw = OpLoad %u %sub', '%raw = OpCopyObject %u %c0')
        asm = '\n'.join(line for line in asm.splitlines() if '%sub' not in line and '%lt' not in line)
    if case == 'badorder':
        asm = asm.replace('OpReturn\nOpFunctionEnd', 'OpReturn\n%early = OpLabel\nOpReturn\nOpFunctionEnd')
    if case == 'inputs':
        asm = asm.replace(' %sub %lt', ' %sub %lt %sg %total %width')
        asm = asm.replace('OpDecorate %sub', '''OpDecorate %sg BuiltIn SubgroupId
OpDecorate %total BuiltIn NumSubgroups
OpDecorate %width BuiltIn SubgroupSize
OpDecorate %sub''')
        asm = asm.replace('%sub = OpVariable', '''%sg = OpVariable %pi Input
%total = OpVariable %pi Input
%width = OpVariable %pi Input
%sub = OpVariable''')
    return assemble(asm, version)


def dims(n):
    if n == 192: return 8, 4, 6
    return (16, n // 16, 1) if n % 16 == 0 else (n, 1, 1)


# One word per invocation. The lane and all the indices come from the shader. The output address comes from its original local invocation input.
HELPER = '''%help = OpFunction %u None %fn1
%arg = OpFunctionParameter %u
%label = OpLabel
%id = OpLoad %u %sub
%src = OpBitwiseXor %u %id %c17
%q = OpGroupNonUniformShuffle %u %c3 %arg %src
OpReturnValue %q
OpFunctionEnd'''
RETURNING = '''%help = OpFunction %u None %fn1
%arg = OpFunctionParameter %u
%label = OpLabel
%id = OpLoad %u %sub
%low = OpULessThan %b %id %c16
OpSelectionMerge %join None
OpBranchConditional %low %early %join
%early = OpLabel
OpReturnValue %arg
%join = OpLabel
%q = OpGroupNonUniformIAdd %u %c3 Reduce %arg
OpReturnValue %q
OpFunctionEnd'''
BODIES = {
    'index': '%r = OpGroupNonUniformShuffle %u %c3 %v %index',
    'bare': '%r = OpGroupNonUniformIAdd %u %c3 Reduce %v',
    'inputs': '''%mygroup = OpLoad %u %sg
%ngroups = OpLoad %u %total
%width32 = OpLoad %u %width
%a0 = OpIMul %u %mygroup %width32
%a1 = OpIAdd %u %a0 %raw
%a2 = OpShiftLeftLogical %u %ngroups %c16
%a3 = OpIAdd %u %a1 %a2
%r = OpGroupNonUniformShuffleXor %u %c3 %a3 %c17''',
    'constant': '''%base = OpBitwiseAnd %u %raw %c4294967264
%which = OpBitwiseOr %u %base %c7
%r = OpGroupNonUniformShuffle %u %c3 %v %which''',
    'bfly': '%r = OpGroupNonUniformShuffleXor %u %c3 %v %c17',
    'spill': '''OpControlBarrier %c3 %c3 %c328
OpMemoryBarrier %c1 %c328
%r = OpGroupNonUniformShuffleXor %u %c3 %v %c17
OpControlBarrier %c2 %c1 %c328''',
    'fence': '''%a0 = OpGroupNonUniformShuffleXor %u %c3 %v %c17
OpMemoryBarrier %c3 %c264
OpControlBarrier %c2 %c3 %c264
%a1 = OpGroupNonUniformShuffleXor %u %c3 %a0 %c17
OpControlBarrier %c3 %c3 %c264
%r = OpGroupNonUniformShuffleXor %u %c3 %a1 %c17''',
    'segment': '%r = OpGroupNonUniformShuffle %u %c3 %v %idx',
    'self': '''%me = OpBitwiseOr %u %seg %lane
%own = OpGroupNonUniformShuffle %u %c3 %v %me
%r = OpGroupNonUniformShuffleXor %u %c3 %own %c0''',
    'localself': '''%me = OpBitwiseAnd %u %i %c31
%r = OpGroupNonUniformShuffle %u %c3 %v %me''',
    'pair': '''%a0 = OpGroupNonUniformShuffle %u %c3 %v %idx
%first = OpBitwiseXor %u %a0 %c17
%a1 = OpGroupNonUniformShuffle %u %c3 %pattern %index
%a2 = OpGroupNonUniformShuffle %u %c3 %v %index
%both = OpIAdd %u %first %a1
%r = OpBitwiseXor %u %both %a2''',
    'range': '''%a0 = OpGroupNonUniformUMin %u %c3 Reduce %v
%a1 = OpGroupNonUniformUMax %u %c3 Reduce %v
%r = OpISub %u %a1 %a0''',
    'mixed': '''OpStore %tmp %v
OpSelectionMerge %done None
OpBranchConditional %left %taken %done
%taken = OpLabel
%own = OpGroupNonUniformShuffle %u %c3 %v %lane
%lo = OpSelect %u %high %c0 %own
%a0 = OpGroupNonUniformIAdd %u %c3 Reduce %lo
%hi = OpSelect %u %high %own %c0
%a1 = OpGroupNonUniformIAdd %u %c3 Reduce %hi
%both = OpSelect %u %high %a1 %a0
OpStore %tmp %both
OpBranch %done
%done = OpLabel
%r = OpLoad %u %tmp''',
    'branch': '''OpStore %tmp %v
OpSelectionMerge %done None
OpBranchConditional %left %taken %done
%taken = OpLabel
%other = OpGroupNonUniformShuffleXor %u %c3 %v %c7
%sum = OpGroupNonUniformIAdd %u %c3 Reduce %other
%mix = OpBitwiseXor %u %other %sum
OpStore %tmp %mix
OpBranch %done
%done = OpLabel
%r = OpLoad %u %tmp''',
    'loop': '''%span = OpBitwiseAnd %u %group %c3
%limit = OpIAdd %u %span %c1
OpStore %tmp %v
OpStore %counter %c0
OpBranch %head
%head = OpLabel
OpLoopMerge %after %next None
OpBranch %test
%test = OpLabel
%j = OpLoad %u %counter
%more = OpULessThan %b %j %limit
OpBranchConditional %more %body %after
%body = OpLabel
%old = OpLoad %u %tmp
%other = OpGroupNonUniformShuffleXor %u %c3 %old %c17
%new = OpIAdd %u %other %i
OpStore %tmp %new
OpBranch %next
%next = OpLabel
%k = OpLoad %u %counter
%inc = OpIAdd %u %k %c1
OpStore %counter %inc
OpBranch %head
%after = OpLabel
%r = OpLoad %u %tmp''',
    'barrier': '''%ptr = OpAccessChain %pw %shared %i
OpStore %ptr %v
OpControlBarrier %c2 %c2 %c264
%across = OpBitwiseXor %u %i %c32
%src = OpAccessChain %pw %shared %across
%val = OpLoad %u %src
OpStore %tmp %val
OpSelectionMerge %done None
OpBranchConditional %left %taken %done
%taken = OpLabel
%other = OpGroupNonUniformShuffleXor %u %c3 %val %c7
OpStore %tmp %other
OpBranch %done
%done = OpLabel
OpControlBarrier %c2 %c2 %c264
%r = OpLoad %u %tmp''',
    'functions': '''%other = OpFunctionCall %u %help %v
%big = OpGroupNonUniformUMax %u %c3 Reduce %other
%r = OpBitwiseXor %u %other %big''',
    'returning': '''%other = OpFunctionCall %u %help %v
%r = OpGroupNonUniformShuffle %u %c3 %other %index''',
    'inline': '''OpStore %tmp %v
%odd = OpBitwiseAnd %u %lane %c2
%even = OpIEqual %b %odd %c0
OpSelectionMerge %done None
OpBranchConditional %even %taken %done
%taken = OpLabel
%other = OpFunctionCall %u %help %v
OpStore %tmp %other
OpBranch %done
%done = OpLabel
%r = OpLoad %u %tmp''',
    'phi': '''OpSelectionMerge %done None
OpBranchConditional %left %taken %done
%taken = OpLabel
%other = OpGroupNonUniformShuffleXor %u %c3 %v %c7
OpBranch %done
%done = OpLabel
%r = OpPhi %u %v %entry %other %taken''',
    'badbar': '''OpSelectionMerge %done None
OpBranchConditional %left %taken %done
%taken = OpLabel
OpControlBarrier %c2 %c2 %c264
OpBranch %done
%done = OpLabel
%r = OpGroupNonUniformShuffle %u %c3 %v %index''',
    'badorder': '''OpSelectionMerge %done None
OpBranchConditional %left %early %done
%done = OpLabel
OpControlBarrier %c2 %c2 %c264
%r = OpGroupNonUniformShuffle %u %c3 %v %index''',
    'depth': '''%delta = OpBitwiseXor %u %i %c237
%distance = OpIAdd %u %delta %c9
%partial = OpGroupNonUniformUMin %u %c3 Reduce %distance
%leader = OpIEqual %b %lane %c0
OpSelectionMerge %join None
OpBranchConditional %leader %save %join
%save = OpLabel
%slot = OpAccessChain %pw %shared %group
OpStore %slot %partial
OpBranch %join
%join = OpLabel
OpControlBarrier %c2 %c2 %c264
%slot2 = OpAccessChain %pw %shared %lowbit
%part = OpLoad %u %slot2
%r = OpGroupNonUniformUMin %u %c3 ClusteredReduce %part %c8''',
    'prefix': '''%a0 = OpGroupNonUniformIAdd %u %c3 InclusiveScan %v
%a1 = OpGroupNonUniformIAdd %u %c3 ExclusiveScan %v
%r = OpBitwiseXor %u %a0 %a1''',
    'ballot': '''%votes = OpGroupNonUniformBallot %v4 %c3 %left
%rank = OpGroupNonUniformBallotBitCount %u %c3 ExclusiveScan %votes
%last = OpGroupNonUniformBallotFindMSB %u %c3 %votes
%revise = OpIAdd %u %rank %last
%r = OpGroupNonUniformShuffle %u %c3 %revise %index''',
    'active': '''OpStore %tmp %v
OpSelectionMerge %join None
OpBranchConditional %left %join %right
%right = OpLabel
%first = OpGroupNonUniformBroadcastFirst %u %c3 %v
%elect = OpGroupNonUniformElect %b %c3
%all = OpGroupNonUniformAll %b %c3 %elect
%any = OpGroupNonUniformAny %b %c3 %elect
%equal = OpGroupNonUniformAllEqual %b %c3 %elect
%one = OpSelect %u %elect %c1 %c0
%two = OpSelect %u %all %c2 %c0
%three = OpSelect %u %any %c4 %c0
%four = OpSelect %u %equal %c8 %c0
%m0 = OpIAdd %u %one %two
%m1 = OpIAdd %u %three %four
%m2 = OpIAdd %u %m0 %m1
%result = OpBitwiseXor %u %first %m2
OpStore %tmp %result
OpBranch %join
%join = OpLabel
%r = OpLoad %u %tmp''',
    'laneonly': '%r = OpCopyObject %u %lane',
}


def value(i):
    return (i * 0x9e3779b9 + 17) & M


def pattern(i):
    return (i // 32 << 16) | (1 << (i % 8))


def reference(case, n, cluster=0):
    result = []
    for start in range(0, n, 32):
        v = [value(start + k) for k in range(32)]
        if case in ('loop', 'header', 'loopbar'):
            for _ in range(3 if case == 'loopbar' else 1 + (start // 32) % 4):
                v = [(v[k ^ 17] + start + k) & M for k in range(32)]
        for k in range(32):
            i = start + k
            if case in REDUCE:
                size = cluster or 32
                base = i // size * size
                vals = [(pattern if case in ('and', 'or') else value)(j) for j in range(base, base + size)]
                if case in ('and', 'or', 'xor'): r = functools.reduce({'and': operator.and_, 'or': operator.or_, 'xor': operator.xor}[case], vals)
                elif case == 'sum': r = sum(vals)
                elif case[0] == 's': r = (min if case == 'smin' else max)(vals, key=spv.s32)
                else: r = (min if case == 'min' else max)(vals)
            elif case in EXTRA:
                size = cluster or 32
                ids = range(i // size * size, (i // size + 1) * size)
                if case == 'mul': r = math.prod(value(j) | 1 for j in ids)
                elif case == 'fmul': r = spv.f2b(math.prod(3 if j % 32 == j // 32 else 1 for j in ids))
                elif case.startswith('f'):
                    r = spv.f2b({'fmin': min, 'fmax': max, 'fsum': sum}[case](j ^ 17 for j in ids))
                else:
                    hits = sum(j < 32 or j % 32 == j // 32 for j in ids)
                    r = int({'land': hits == size, 'lor': hits > 0, 'lxor': hits % 2}[case])
            elif case == 'prefix': r = sum(v[:k+1]) ^ sum(v[:k])
            elif case == 'bare': r = sum(v)
            elif case == 'inputs': r = (n // 32 << 16) + (i ^ 17)
            elif case == 'constant': r = v[7]
            elif case == 'depth': r = min((j ^ 237) + 9 for j in range(n))
            elif case == 'active': r = v[k] if k < 16 else v[16] ^ (4 + (k == 16))
            elif case == 'ballot': r = min(31 - k, 16) + 15
            elif case in ('bfly', 'segment', 'fence'): r = v[k ^ 17]
            elif case in ('index', 'signed'): r = v[31 - k]
            elif case == 'FMin': r = 0x80000000
            elif case == 'FMax': r = 0
            elif case == 'pair': r = ((v[k ^ 17] ^ 17) + pattern(start + 31 - k)) ^ v[31 - k]
            elif case == 'range': r = max(v) - min(v)
            elif case == 'mixed': r = sum(v[:16]) if k < 16 else v[k]
            elif case == 'vote':
                count = start // 32 % 16 + 3
                r = v[31 - k] ^ (count << 8 | min(k, count))
            elif case in ('self', 'localself', 'loop', 'header', 'loopbar'): r = v[k]
            elif case == 'branch': r = v[k ^ 7] ^ sum(v[:16]) if k < 16 else v[k]
            elif case == 'barrier': r = value((i ^ 32) ^ (7 if k < 16 else 0))
            elif case == 'functions': r = v[k ^ 17] ^ max(v)
            elif case == 'returning': r = sum(v[16:]) if k < 16 else v[31 - k]
            elif case == 'inline': r = v[k] if k & 2 else v[k ^ 17]
            else: raise AssertionError(case)
            result.append(r & M)
    return result


class Invocation(spv.Lane):
    """Use spv_mesh_run for values, pointers and arithmetic. Yield between instructions, including inside a function. A real barrier stops the
    invocation at its exact instruction and call site. Also trap races when the scheduler happened to execute the accesses in the right order."""
    def call(self, fid, args, path=()):
        m, fn = self.mod, self.mod.funcs[fid]
        saved = getattr(self, 'fvars', None), getattr(self, 'ftypes', None), getattr(self, 'vals', None)
        self.fvars, self.ftypes, self.vals = {}, {}, dict(zip(fn['params'], args))
        blk, prev = fn['order'][0], None
        while True:
            self.env.blocks += 1
            if self.env.blocks > spv.BLOCK_LIMIT: raise AssertionError('loop did not finish')
            for pc, (rid, op, a) in enumerate(fn['blocks'][blk]):
                yield None
                if op in ('OpSelectionMerge', 'OpLoopMerge', 'OpMemoryBarrier', 'OpLine', 'OpNoLine'): continue
                if op == 'OpControlBarrier':
                    yield (*path, blk, pc)
                elif op == 'OpVariable':
                    t = self.ftypes[rid] = m.types[a[0]][1][1]
                    self.fvars[rid] = self.v(a[2]) if len(a) > 2 else m.zero(t)
                    self.vals[rid] = spv.Ptr('func', (self.fvars, self.ftypes, rid), ())
                elif op == 'OpStore': self.store(self.v(a[0]), self.v(a[1]))
                elif op == 'OpFunctionCall':
                    self.vals[rid] = yield from self.call(a[1], [self.v(x) for x in a[2:]], (*path, rid))
                elif op == 'OpPhi':
                    self.vals[rid] = next(self.v(v) for v, block in zip(a[1::2], a[2::2]) if block == prev)
                elif op in ('OpBranch', 'OpBranchConditional', 'OpSwitch'):
                    if op == 'OpSwitch':
                        to = next((dest for case, dest in zip(a[2::2], a[3::2]) if int(case, 0) & M == self.v(a[0])), a[1])
                    else: to = a[0] if op == 'OpBranch' else a[1] if self.v(a[0]) else a[2]
                    prev, blk = blk, to
                    break
                elif op in ('OpReturn', 'OpReturnValue'):
                    result = self.v(a[0]) if a else None
                    self.fvars, self.ftypes, self.vals = saved
                    return result
                else: self.vals[rid] = self.exec(op, a)
            else: raise AssertionError('unterminated block')

    def load(self, p, t):
        if p.mem == 'in':
            b = self.mod.builtin[p.key]
            if b == 'LocalInvocationIndex': return self.lane
            if b == 'LocalInvocationId':
                x, y, _ = dims(self.mod.local_size)
                return spv.getpath((self.lane % x, self.lane // x % y, self.lane // (x * y)), p.path)
            raise AssertionError('remaining input ' + b)
        if p.mem == 'shared':
            self.access(p, 'read')
            return self.env.shared[p.key, p.path]
        return super().load(p, t)

    def store(self, p, v):
        if p.mem == 'sb':
            assert p.path == (0, self.lane) and self.lane not in self.env.results
            self.env.results[self.lane] = v
            return
        if p.mem == 'shared': self.access(p, 'write')
        super().store(p, v)

    def access(self, p, kind):
        t = self.mod.types[self.mod.gvars[p.key][0]][1][1]
        if p.path:
            assert self.mod.types[t][0] == 'OpTypeArray' and len(p.path) == 1
            assert 0 <= p.path[0] < self.mod.cval[self.mod.types[t][1][1]], p.path
        at = p.key, p.path
        previous, who = self.env.access.get(at, (kind, self.lane))
        if who != self.lane and not (previous == kind and kind in ('read', 'init', 'atomic')):
            raise AssertionError(f'{at} {previous} and {kind} without a barrier')
        self.env.access[at] = kind, who if who == self.lane else None

    def exec(self, op, a):
        if op == 'OpUConvert':
            return self.v(a[1]) & ((1 << int(self.mod.types[a[0]][1][0])) - 1)
        if op == 'OpAtomicStore':
            p = self.v(a[0])
            self.access(p, 'init')
            self.env.shared[p.key, p.path] = self.v(a[3])
            return
        if op.startswith('OpAtomic'):
            p = self.v(a[1])
            self.access(p, 'atomic')
            old, v = self.env.shared[p.key, p.path], self.v(a[4])
            f = {'IAdd': operator.add, 'Or': operator.or_, 'Xor': operator.xor, 'And': operator.and_, 'UMin': min, 'UMax': max,
                 'SMin': lambda x, y: min(x, y, key=spv.s32), 'SMax': lambda x, y: max(x, y, key=spv.s32)}[op[8:]]
            self.env.shared[p.key, p.path] = f(old, v) & M
            return old
        return super().exec(op, a)


def execute(mod):
    env = spv.Env(mod, 0, 0, {}, {})
    env.results, env.access = {}, {}
    barriers = 0
    for f in mod.funcs.values():
        for b in f['blocks'].values():
            for _, op, a in b:
                if op.startswith('OpGroupNonUniform'): raise AssertionError(op + ' still runs on hardware lanes')
                if op != 'OpControlBarrier': continue
                assert [mod.cval[x] for x in a] == [2, 2, 0x108]
                barriers += 1
    tasks = [Invocation(env, i).run() for i in range(mod.local_size)]
    rnd = random.Random(9)
    while True:
        ready = list(range(mod.local_size))
        stops = set()
        while ready:
            rnd.shuffle(ready)
            again = []
            for i in ready:
                for _ in range(rnd.randint(1, 13)):
                    stop = next(tasks[i], 'done')
                    if stop is not None:
                        stops.add(stop)
                        break
                else: again.append(i)
            ready = again
        if len(stops) != 1: raise AssertionError(f'invocations stopped at different barriers {stops}')
        if stops == {'done'}: break
        env.access.clear()
    return [env.results[i] for i in range(mod.local_size)], barriers


@unittest.skipUnless(all(map(shutil.which, ('cc', 'spirv-as', 'spirv-dis', 'spirv-val'))), 'needs a C compiler and SPIR-V Tools')
class ComputeLanes(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.exe = build(Path(cls.tmp.name))
        cls.device = build_device(Path(cls.tmp.name)) if os.environ.get('SWIFTSHADER') else None

    def plan(self, data, size=16, width=64, *, limits=None, pin=0, variant=0, shared=32768, warning='', flags=1, **settings):
        env = {k: v for k, v in os.environ.items() if not k.startswith('DM_VK_')}
        args = [size, *(limits or (size, size)), shared, width, pin, variant, flags]
        p = subprocess.run([self.exe, *map(str, args)], input=data, capture_output=True, env=dict(env, **settings), timeout=10)
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        if warning: self.assertIn(warning, p.stderr.decode())
        else: self.assertEqual(p.stderr, b'')
        return p.stdout

    def compare(self, case, n, width=64, *, limit=32768, **opts):
        return self.check_module(case, shader(case, n, width, **opts), width, reference(case, n, opts.get('cluster', 0)), limit)

    def check_module(self, case, data, width, want, limit=32768):
        out = self.plan(data, 16, width, shared=limit)
        self.assertEqual(self.plan(data, 4, width, shared=limit), out)
        m = checked(out)
        self.assertEqual(list(m.builtin.values()).count('LocalInvocationIndex'), 1)
        self.assertFalse(any(b.startswith('Subgroup') or b == 'NumSubgroups' for b in m.builtin.values()))
        got, barriers = execute(m)
        self.check_values(case, got, want)
        if self.device:
            n = len(want)
            p = subprocess.run([self.device, str(n)], input=out, stdout=subprocess.PIPE, timeout=20)
            if p.returncode != 77:  # 77: larger than this device allows, checked above without it
                self.assertEqual(p.returncode, 0)
                self.check_values(case, struct.unpack(f'<{n}I', p.stdout), want)
        return m, barriers

    def check_values(self, case, got, want):
        self.assertEqual(len(got), len(want))
        for i, (v, ref) in enumerate(zip(got, want)):
            if v != ref: self.fail(f'{case}, invocation {i}: {v:#010x}, expected {ref:#010x}')

    def test_warps(self):
        for n in SIZES:
            for case in ('bfly', 'index', 'sum', 'min', 'max', 'or', 'vote'):
                for width in (32, 64):
                    with self.subTest(case=case, n=n, width=width):
                        self.compare(case, n, width)

    def test_a_refused_program_is_asked_for_again(self):
        data = shader('sum', 128, 64)
        self.assertEqual(self.plan(data, warning='without optimization: 0', REFUSE_ONCE='1'), self.plan(data))

    def test_exchange_values(self):
        # Compare actual results even if a rewrite left unused declarations in the module.
        for case in ('bfly', 'index', 'segment', 'constant', 'vote'):
            with self.subTest(case=case):
                src = shader(case, 64)
                own, _ = execute(checked(self.plan(src, DM_VK_ONE_LANE='123')))
                self.check_values(case, own, [value(i) ^ (256 if case == 'vote' else 0) for i in range(64)])
                got, _ = execute(checked(self.plan(src)))
                self.check_values(case, got, reference(case, 64))

    def test_scope(self):
        m, barriers = self.compare('fence', 64, limit=256)
        fences = [a for f in m.funcs.values() for b in f['blocks'].values() for _, op, a in b if op == 'OpMemoryBarrier']
        self.assertEqual([[m.cval[x] for x in a] for a in fences], [[2, 0x108]])
        self.assertEqual(barriers, 5)   # the two program barriers also protect reuse of the one available row
        # A shader spilling shared storage to a buffer orders its accesses too. Keep device scope on either kind of barrier.
        m = checked(self.plan(shader('spill', 64)))
        scopes = [[m.cval[x] for x in a] for f in m.funcs.values() for b in f['blocks'].values() for _, op, a in b if op.endswith('Barrier')]
        self.assertEqual(scopes, [[2, 2, 0x148], [1, 0x148], [2, 2, 0x108], [2, 1, 0x148]])

    def test_input_types(self):
        # Int16 and Int64 are optional on a device. Validate and run these cases on the host.
        for case in ('shortindex', 'wideindex'):
            with self.subTest(case=case):
                out = self.plan(shader(case, 64))
                self.check_values(case, execute(checked(out))[0], reference('vote', 64))
        with self.subTest(case='wideballot'):
            src = shader('wideballot', 64)
            self.assertEqual(self.plan(src, warning='ballot'), src)
        self.compare('signed', 64)

    def test_signed_zero(self):
        for case in ('FMin', 'FMax'):
            with self.subTest(case=case):
                self.compare(case, 64)

    def test_line_numbers(self):
        for case, end in [('branch', 'OpReturn'), ('inline', 'OpReturnValue')]:
            with self.subTest(case=case):
                # A line and column matching the shuffle's result id must stay literal across a branch or inlined call.
                asm = subprocess.check_output(['spirv-dis', '--raw-id', '-'], input=shader(case, 64)).decode()
                number = next(line.split()[0][1:] for line in asm.splitlines() if 'OpGroupNonUniformShuffle' in line)
                asm = asm.replace('OpDecorate', '%file = OpString "sample.comp"\nOpDecorate', 1)
                asm = asm.replace(end, f'OpLine %file {number} {number}\n{end}', 1)
                src = subprocess.check_output(['spirv-as', '--target-env', 'spv1.3', '--preserve-numeric-ids', '-o', '-', '-'], input=asm.encode())
                checked(src)
                m, _ = self.check_module(case, src, 64, reference(case, 64))
                positions = [a[1:] for f in m.funcs.values() for b in f['blocks'].values() for _, op, a in b if op == 'OpLine']
                self.assertEqual(positions, [[number, number]])

    def test_flow(self):
        for case, n in [('segment', 192), ('branch', 64), ('loop', 256), ('header', 128), ('functions', 96), ('returning', 96), ('inline', 64), ('barrier', 128)]:
            with self.subTest(case=case):
                _, barriers = self.compare(case, n, lid=False, shared=n if case == 'barrier' else 0, version='spv1.5')
                if case == 'barrier': self.assertEqual(barriers, 3)   # both program barriers and the shuffle
        self.compare('bare', 32, 32, lid=False)
        self.compare('inputs', 192, lid=False, version='spv1.5')
        _, count = self.compare('loopbar', 64)
        self.assertEqual(count, 2)   # the program's own barrier on each turn and the shuffle, no workgroup vote

    def test_reductions(self):
        for case in REDUCE:
            for size in (0, 8, 32):
                with self.subTest(case=case, cluster=size):
                    self.compare(case, 64, cluster=size)

    @unittest.skipUnless(shutil.which('glslangValidator'), 'needs glslangValidator')
    def test_library_form(self):
        # Use the actual library builder's 32 shuffles -> two reductions pass, with distinct inputs for the two warps.
        sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
        import test_vk_warp_reduce as redux
        for op, (_, _, _, combine) in redux.OPS.items():
            with self.subTest(op=op):
                src = redux.source(op).replace('io.w[gl_SubgroupInvocationID]', 'gl_LocalInvocationIndex * 0x9e3779b9u + 3u')
                src = src.replace('64u + gl_SubgroupInvocationID', 'gl_LocalInvocationIndex')
                before, mod, changed, val = redux.build(Path(self.tmp.name), src)
                self.assertEqual(val.returncode, 0, val.stderr)
                self.assertEqual(changed, 1)
                want = [functools.reduce(combine, ((i * 0x9e3779b9 + 3) & M for i in range(j, j + 32))) for j in (0, 32) for _ in range(32)]
                checked(before.data())
                _, barriers = self.check_module(op, before.data(), 64, want)
                self.assertEqual(barriers, 3)   # one ballot, then 32 reads of the same value
                _, barriers = self.check_module(op, mod.data(), 64, want)
                self.assertEqual(barriers, 2)

    def test_other_reductions(self):
        for case in EXTRA:
            for size in (0, 8, 32):
                with self.subTest(case=case, cluster=size):
                    self.compare(case, 64, 32, cluster=size)

    def test_two_stage_and_votes(self):
        self.compare('depth', 256, 32, shared=8, lid=False)
        for case in ('active', 'ballot', 'prefix'):
            with self.subTest(case=case):
                self.compare(case, 64, 32, lid=False)

    def test_cost(self):
        for case, count, words in [('self', 0, 0), ('localself', 0, 0), ('index', 1, 256), ('pair', 1, 512),
                                   ('sum', 2, 8), ('vote', 3, 264), ('range', 2, 16), ('mixed', 2, 8)]:
            with self.subTest(case=case):
                m, barriers = self.compare(case, 256)
                self.assertEqual(barriers, count)
                shared = [m.types[p][1][1] for p, sc, *_ in m.gvars.values() if sc == 'Workgroup']
                self.assertEqual(sum(m.cval[m.types[t][1][1]] if m.types[t][0] == 'OpTypeArray' else 1 for t in shared), words)
        self.compare('barrier', 128, shared=128, limit=1024)
        self.compare('pair', 64, limit=256)
        self.compare('range', 64, limit=8)
        for limit, count in [(512, 5), (256, 9)]:
            _, barriers = self.compare('fsum', 64, 32, limit=limit)
            self.assertEqual(barriers, count)

    def test_fallback(self):
        for case, n, limit, reason in [('index', 48, 32768, 'multiple of 32'), ('badbar', 64, 32768, 'barrier'),
                                       ('phi', 64, 32768, 'a phi'), ('headerbar', 128, 32768, 'barrier'), ('badorder', 64, 32768, 'out of order'),
                                       ('barrier', 128, 1023, 'workgroup memory'), ('barrier', 128, 511, 'program\'s workgroup memory')]:
            with self.subTest(case=case, limit=limit):
                src = shader(case, n, shared=n if case == 'barrier' else 0)
                out = self.plan(src, shared=limit, warning=reason)
                self.assertEqual(out, self.plan(src, DM_VK_ONE_LANE='123'))
                checked(out)

    def test_only_votes_or_lane(self):
        for case in ('voteonly', 'laneonly'):
            src = shader(case, 64)
            before = self.plan(src, DM_VK_ONE_LANE='123')
            self.assertNotEqual(src, before)
            self.assertEqual(self.plan(src), before)
            checked(before)

    def test_native_words_and_pipeline(self):
        for size, width, limits, pin in [(32, 32, None, 0), (32, 64, None, 0), (64, 64, None, 0), (128, 64, (64, 128), 64),
                                          (16, 32, (16, 32), 32), (32, 64, (16, 64), 64), (64, 32, (32, 64), 32)]:
            for case in ('index', 'sum', 'vote'):
                src = shader(case, 256, width)
                for i, variant in enumerate((0, 4, 5)):
                    with self.subTest(size=size, width=width, pin=pin, case=case, variant=variant):
                        self.assertEqual(self.plan(src, size, width, limits=limits, pin=pin, variant=variant, DM_VK_SHUFFLE_LDS=str(i)), src)
        # Two paths that already changed words on fixed 64. The module hashes are from the original replay.
        src = shader('constant', 256)
        for width, digest in [(64, '8d689443df292bc54c4142aa28a0b0d7c2287d34eac97871c601817b91e6f053'),
                              (32, 'd5a528b8fc1e6aac9a26607d5017e8d57e277bcaaed8faa7c1320d839a71d9ba')]:
            out = self.plan(src, 64, width, DM_VK_HALF_BCAST='32')
            checked(out)
            self.assertEqual(hashlib.sha256(out).hexdigest(), digest)
        self.assertEqual(self.plan(src, 128, limits=(64, 128), DM_VK_SUBGROUP_PIN='0'), self.plan(src))
        self.assertEqual(self.plan(src, flags=0), src)


if __name__ == '__main__':
    unittest.main()
