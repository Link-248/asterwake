"""The Android renderer's vka_spv_match (dm/gfx/vk_android/vka_spv_match.inc, DM_VK_MATCH):
native lowering of Ampere MATCH.ANY and MATCH.ALL via OpGroupNonUniformBallot / BroadcastFirst / AllEqual.

Validates EVERY patched module with spirv-val (--target-env vulkan1.1 & vulkan1.3) and simulates exact lane-mask
and predicate semantics across wave32, wave64, and wave128 for:
- MATCH.ANY (32-bit and 64-bit values) and MATCH.ALL (mask + boolean predicate);
- All 3 input shuffle shapes: wide 64/128-lane (lane & ~31) | k, narrow 32-lane bare k, and half_bcast-lowered
  OpSelect((lane & ~31) != 0, Broadcast(32+k), Broadcast(k));
- Both VKA_MATCH_VOTE (AllEqual fast path) and ballot-only mode, plus VKA_MATCH_WAVE32 single-instruction MATCH.ALL;
- Capability injection when input omits GroupNonUniformBallot / GroupNonUniformVote / v4uint / OpConstantTrue;
- Signed int SubgroupLocalInvocationId;
- Complete dead shuffle / broadcast elimination (0 shuffles/broadcasts remaining);
- Non-uniform control flow / partially active subgroups: all-same, all-different, 2-5 distinct values, single active
  lane, alternating active lanes, warp-0 uniform + warp-1 divergent, warp-0 empty + warp-1 active;
- Negative cases left strictly untouched."""
from pathlib import Path
import random
import re
import shutil
import subprocess
import tempfile
import unittest

VKA = Path(__file__).resolve().parents[1] / 'vk_android'
TOOL = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vka_spvpatch.h"
int main(int c, char **v) {
    static uint32_t w[1 << 20];
    unsigned flags = (unsigned)strtoul(v[1], 0, 0);
    int run_hb = c >= 5 && !strcmp(v[4], "hb");
    FILE *f = fopen(v[2], "rb"); size_t n = fread(w, 4, 1 << 20, f), on = 0, hn = 0; int k = 0, hk = 0; fclose(f);
    uint32_t *cur = w; size_t cn = n; uint32_t *hb = NULL;
    if (run_hb) {
        char e[200] = "";
        hb = vka_spv_half_bcast(cur, cn, &hn, &hk, e, sizeof e);
        if (!hb) { fprintf(stderr, "hb failed: %s\n", e); return 2; }
        cur = hb; cn = hn;
    }
    uint32_t *o = vka_spv_match(cur, cn, flags, &on, &k);
    if (o) { f = fopen(v[3], "wb"); fwrite(o, 4, on, f); fclose(f); free(o); }
    free(hb);
    printf("%d", k); return 0;
}
'''


def header(with_ballot=True, with_lane=True, signed_lane=False, with_v4=True):
    caps = ['OpCapability Shader', 'OpCapability GroupNonUniform']
    if with_ballot: caps.append('OpCapability GroupNonUniformBallot')
    caps.append('OpCapability GroupNonUniformShuffle')
    ep_vars = ('%lane ' if with_lane else '') + '%gid'
    lines = caps + [
        'OpMemoryModel Logical GLSL450',
        f'OpEntryPoint GLCompute %main "main" {ep_vars}',
        'OpExecutionMode %main LocalSize 64 1 1',
    ]
    if with_lane: lines.append('OpDecorate %lane BuiltIn SubgroupLocalInvocationId')
    lines += [
        'OpDecorate %gid BuiltIn GlobalInvocationId',
        'OpDecorate %arr ArrayStride 4',
        'OpDecorate %blk Block',
        'OpMemberDecorate %blk 0 Offset 0',
        'OpDecorate %io DescriptorSet 0',
        'OpDecorate %io Binding 0',
        '%void = OpTypeVoid',
        '%fnv = OpTypeFunction %void',
        '%bool = OpTypeBool',
        '%uint = OpTypeInt 32 0',
        '%int = OpTypeInt 32 1',
        '%float = OpTypeFloat 32',
        '%v3uint = OpTypeVector %uint 3',
    ]
    if with_v4: lines.append('%v4uint = OpTypeVector %uint 4')
    if with_lane:
        lines.append(f'%pin = OpTypePointer Input {"%int" if signed_lane else "%uint"}')
    lines += [
        '%pin3 = OpTypePointer Input %v3uint',
        '%arr = OpTypeRuntimeArray %uint',
        '%blk = OpTypeStruct %arr',
        '%pblk = OpTypePointer StorageBuffer %blk',
        '%pu = OpTypePointer StorageBuffer %uint',
    ]
    if with_lane: lines.append('%lane = OpVariable %pin Input')
    lines += [
        '%gid = OpVariable %pin3 Input',
        '%io = OpVariable %pblk StorageBuffer',
        '%sub = OpConstant %uint 3',
        '%u0 = OpConstant %uint 0',
        '%u1 = OpConstant %uint 1',
        '%u2 = OpConstant %uint 2',
        '%u3 = OpConstant %uint 3',
        '%u4 = OpConstant %uint 4',
        '%u5 = OpConstant %uint 5',
        '%hi = OpConstant %int -32',
        '%n32 = OpConstant %int 32',
    ]
    if with_ballot: lines.append('%true = OpConstantTrue %bool')
    lines += [f'%i{k} = OpConstant %int {k}' for k in range(32)]
    lines += [f'%u_k{k} = OpConstant %uint {k}' for k in range(32)]
    lines += [f'%b{1 << j} = OpConstant %int {(1 << j) - (1 << 32) if j == 31 else (1 << j)}' for j in range(6, 32)]
    return '\n'.join(lines) + '\n'


BIT = lambda k: f'%i{1 << k}' if k < 5 else '%n32' if k == 5 else f'%b{1 << k}'

BODY = '''%main = OpFunction %void None %fnv
%entry = OpLabel
%g = OpLoad %v3uint %gid
%x = OpCompositeExtract %uint %g 0
%at = OpIMul %uint %x %u4
%at1 = OpIAdd %uint %at %u1
%at2 = OpIAdd %uint %at %u2
%at3 = OpIAdd %uint %at %u3
%pa = OpAccessChain %pu %io %u0 %at
%pb = OpAccessChain %pu %io %u0 %at1
%pc = OpAccessChain %pu %io %u0 %at2
%pd = OpAccessChain %pu %io %u0 %at3
%ua = OpLoad %uint %pa
%ub = OpLoad %uint %pb
%a = OpBitcast %int %ua
%b = OpBitcast %int %ub
'''


def module(two=False, lanes=range(32), odd=None, flip=0, narrow=False, match_all=False,
           with_ballot=True, signed_lane=False, with_v4=True, or_zero=False):
    with_lane = (not narrow) or match_all
    if match_all: with_ballot = True; with_v4 = True
    lane_t = '%int' if signed_lane else '%uint'
    s, last = [], '%i0' if or_zero else None
    for k, n in enumerate(lanes):
        conds = []
        for h in 'ab'[:1 + two]:
            v = 'b' if odd == k else h; i = f'{h}{k}'
            if narrow:
                idx_id = f'%u_k{n}'
            else:
                s.append(f'%l{i} = OpLoad {lane_t} %lane')
                if signed_lane:
                    s.append(f'%j{i} = OpCopyObject %int %l{i}')
                else:
                    s.append(f'%f{i} = OpBitcast %float %l{i}\n%j{i} = OpBitcast %int %f{i}')
                s.append(f'%m{i} = OpBitwiseAnd %int %j{i} %hi')
                if n: s.append(f'%o{i} = OpBitwiseOr %int ' + (f'%i{n} %m{i}' if flip & 1 else f'%m{i} %i{n}'))
                s.append(f'%n{i} = OpBitcast %uint %{"o" if n else "m"}{i}')
                idx_id = f'%n{i}'
            s.append(f'%d{i} = OpBitcast %float %{v}\n%s{i} = OpGroupNonUniformShuffle %float %sub %d{i} {idx_id}\n%r{i} = OpBitcast %int %s{i}')
            s.append(f'%c{i} = OpIEqual %bool ' + (f'%{h} %r{i}' if flip & 2 else f'%r{i} %{h}'))
            conds.append(f'%c{i}')
        if two: s.append(f'%w{k} = OpLogicalAnd %bool {conds[0]} {conds[1]}')
        s.append(f'%q{k} = OpSelect %int {f"%w{k}" if two else conds[0]} {BIT(k)} %i0')
        if last: s.append(f'%z{k} = OpBitwiseOr %int ' + (f'%q{k} {last}' if flip & 4 else f'{last} %q{k}')); last = f'%z{k}'
        else: last = '%q0'
    if match_all:
        # Ryujinx InstEmitAmpereTensor.AMatch (all = true):
        # active = EmitBallot(true) -> Ballot(true)[lane >> 5] (or .x when narrow)
        # same = matchMask & active; pred = (same == active); rd = pred ? same : 0
        s.append('%ab_v = OpGroupNonUniformBallot %v4uint %sub %true')
        if narrow:
            s.append('%act_u = OpCompositeExtract %uint %ab_v 0')
        else:
            s.append(f'%al_raw = OpLoad {lane_t} %lane')
            if signed_lane:
                s.append('%al_u = OpBitcast %uint %al_raw')
            else:
                s.append('%al_u = OpCopyObject %uint %al_raw')
            s.append('%ahalf = OpShiftRightLogical %uint %al_u %u5')
            s.append('%act_u = OpVectorExtractDynamic %uint %ab_v %ahalf')
        s.append('%act = OpBitcast %int %act_u')
        s.append(f'%same = OpBitwiseAnd %int {last} %act')
        s.append('%allp = OpIEqual %bool %same %act')
        s.append('%rd_i = OpSelect %int %allp %act %i0')
        s.append('%rd_u = OpBitcast %uint %rd_i')
        s.append('%pred_u = OpSelect %uint %allp %u1 %u0')
        s.append('OpStore %pc %rd_u\nOpStore %pd %pred_u')
    else:
        s.append(f'%out = OpBitcast %uint {last}\nOpStore %pc %out\nOpStore %pd %u0')
    return header(with_ballot=with_ballot, with_lane=with_lane, signed_lane=signed_lane, with_v4=with_v4) + BODY + '\n'.join(s) + '\nOpReturn\nOpFunctionEnd\n'


def run_subgroup(text, active, size, a, b):
    """Subgroup lockstep SPIR-V interpreter supporting wave32/64/128, non-uniform active masks,
    OpGroupNonUniformBallot / BroadcastFirst / Broadcast / Shuffle / AllEqual."""
    d, blocks, order, fns, params = {}, {}, {}, {}, {}; cur = fn = None
    for ln in text.splitlines():
        t = ln.split(';')[0].split()
        if not t: continue
        r, t = (t[0], t[2:]) if len(t) > 1 and t[1] == '=' else (None, t)
        if t[0] == 'OpFunction': fn = r; params[fn] = []
        elif t[0] == 'OpFunctionParameter': params[fn].append(r)
        elif t[0] == 'OpLabel': cur = r; blocks[r] = []; order[r] = len(order); fns.setdefault(fn, r)
        elif t[0] == 'OpFunctionEnd': fn = cur = None
        elif cur: blocks[cur].append((r, t))
        elif r: d[r] = t
    lane_m = re.search(r'OpDecorate (%\w+) BuiltIn SubgroupLocalInvocationId', text)
    lane = lane_m[1] if lane_m else None
    gid = re.search(r'OpDecorate (%\w+) BuiltIn GlobalInvocationId', text)[1]
    M = 0xffffffff
    const = {}
    for r, t in d.items():
        if t[0] == 'OpConstant': const[r] = int(t[2]) & M
        elif t[0] == 'OpConstantTrue': const[r] = 1
        elif t[0] == 'OpConstantFalse': const[r] = 0
        elif t[0] == 'OpConstantNull': const[r] = 0
    stored_c, stored_d = {}, {}

    def call(fn_name, args):
        env = {i: dict(const, **dict(zip(params[fn_name], v))) for i, v in args.items()}
        pc = {i: fns[fn_name] for i in args}; was = dict.fromkeys(args); out = {}; steps = 0
        while pc:
            bl = min(pc.values(), key=order.get); on = [i for i in pc if pc[i] == bl]; steps += 1
            assert steps < 2000, f'infinite loop / GPU hang detected! steps={steps}'
            for r, t in blocks[bl]:
                op, x = t[0], t[1:]; e = lambda i, k: env[i][x[k]]; v = {}
                if op == 'OpPhi': v = {i: env[i][x[1 + x[2::2].index(was[i]) * 2]] for i in on}
                elif op == 'OpLoad':
                    v = {i: (i if lane and x[1] == lane else (i, 0, 0) if x[1] == gid else (a, b)[e(i, 1) % 4][i]) for i in on}
                elif op == 'OpAccessChain': v = {i: e(i, 3) for i in on}
                elif op in ('OpBitcast', 'OpCopyObject'): v = {i: e(i, 1) for i in on}
                elif op == 'OpCompositeExtract': v = {i: e(i, 1)[int(x[2])] for i in on}
                elif op == 'OpVectorExtractDynamic': v = {i: e(i, 1)[e(i, 2)] for i in on}
                elif op == 'OpSelect': v = {i: e(i, 2 if e(i, 1) else 3) for i in on}
                elif op == 'OpLogicalNot': v = {i: int(not e(i, 1)) for i in on}
                elif op == 'OpNot': v = {i: (~e(i, 1)) & M for i in on}
                elif op == 'OpGroupNonUniformShuffle':
                    v = {i: env[e(i, 3)][x[2]] if e(i, 3) in on else 0xdeadbeef for i in on}
                elif op == 'OpGroupNonUniformBroadcast':
                    src_lane = e(on[0], 3)
                    val_src = env[src_lane][x[2]] if src_lane in on else 0xdeadbeef
                    v = dict.fromkeys(on, val_src)
                elif op == 'OpGroupNonUniformBroadcastFirst':
                    v = dict.fromkeys(on, env[min(on)][x[2]])
                elif op == 'OpGroupNonUniformBallot':
                    n = sum(1 << i for i in on if e(i, 2))
                    v = dict.fromkeys(on, tuple((n >> (32 * j)) & M for j in range(4)))
                elif op == 'OpGroupNonUniformAllEqual':
                    vals = {e(i, 2) for i in on}
                    v = dict.fromkeys(on, int(len(vals) <= 1))
                elif op == 'OpFunctionCall':
                    v = call(x[1], {i: [env[i][y] for y in x[2:]] for i in on})
                elif op == 'OpStore':
                    for i in on:
                        slot = e(i, 0) % 4
                        if slot == 2: stored_c[i] = e(i, 1)
                        elif slot == 3: stored_d[i] = e(i, 1)
                    continue
                elif op in ('OpLoopMerge', 'OpSelectionMerge'): continue
                elif op == 'OpBranch': pc.update(dict.fromkeys(on, x[0]))
                elif op == 'OpBranchConditional': pc.update({i: x[1 if e(i, 0) else 2] for i in on})
                elif op == 'OpReturnValue': out.update({i: e(i, 0) for i in on}); [pc.pop(i) for i in on]
                elif op == 'OpReturn': [pc.pop(i) for i in on]
                else:
                    fn_op = {
                        'OpBitwiseAnd': lambda p, q: p & q, 'OpBitwiseOr': lambda p, q: p | q,
                        'OpLogicalAnd': lambda p, q: int(bool(p and q)), 'OpLogicalOr': lambda p, q: int(bool(p or q)),
                        'OpIEqual': lambda p, q: int(p == q), 'OpINotEqual': lambda p, q: int(p != q),
                        'OpIAdd': lambda p, q: (p + q) & M, 'OpIMul': lambda p, q: (p * q) & M,
                        'OpShiftRightLogical': lambda p, q: p >> q, 'OpUGreaterThanEqual': lambda p, q: int(p >= q),
                        'OpULessThan': lambda p, q: int(p < q),
                    }[op]
                    v = {i: fn_op(e(i, 1), e(i, 2)) for i in on}
                if r:
                    for i in on: env[i][r] = v[i]
            was.update(dict.fromkeys(on, bl))
        return out
    call('%main' if '%main' in fns else re.search(r'OpEntryPoint \w+ (%\w+)', text)[1], {i: [] for i in active})
    return stored_c, stored_d


def lane_patterns(size, rnd):
    """Comprehensive active-lane and value test patterns."""
    actives = [
        list(range(size)),                                  # all active
        [0], [size - 1], [min(17, size - 1)],               # single active lane
        list(range(0, size, 2)),                            # alternating even lanes
        list(range(1, size, 2)),                            # alternating odd lanes
        [i for i in range(size) if (i & 31) in (0, 5, 31)], # sparse per warp
    ]
    if size >= 64:
        actives += [
            list(range(32, size)),                          # warp 0 empty, warp 1+ active
            list(range(0, 32)),                             # warp 0 active, warp 1+ empty
            list(range(0, 32)) + list(range(33, size, 3)),  # warp 0 full, warp 1 sparse
        ]
    actives.append([i for i in range(size) if rnd.random() < 0.5] or [size - 1])
    value_sets = [
        ([42] * size, [99] * size),                                         # all-same
        (list(range(size)), list(range(size))),                             # all-different
        ([i % 2 for i in range(size)], [i % 2 for i in range(size)]),       # 2 distinct values
        ([i % 3 for i in range(size)], [(i // 3) % 2 for i in range(size)]),# 3-6 distinct values
        ([i % 5 for i in range(size)], [7] * size),                         # 5 distinct values
        ([i >> 5 for i in range(size)], [11] * size),                       # warp-0 uniform (0), warp-1 uniform (1)!
        ([5 if i < 32 else i for i in range(size)], [1] * size),            # warp-0 uniform, warp-1 all-different!
        ([rnd.randrange(1 << 32) for _ in range(size)], [rnd.randrange(1 << 32) for _ in range(size)]),
    ]
    return actives, value_sets


@unittest.skipUnless(shutil.which('spirv-as') and shutil.which('spirv-val') and shutil.which('cc'), 'needs SPIRV-Tools and a C compiler')
class Match(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.t = tempfile.TemporaryDirectory(); d = cls.d = Path(cls.t.name); (d / 't.c').write_text(TOOL)
        subprocess.run(['cc', '-g', '-w', '-fsanitize=address,undefined', f'-I{VKA}', f'-I{VKA.parent}', f'-I{VKA.parent}/nvn',
                        '-o', d / 't', d / 't.c', *(VKA / f for f in ('vka_spvpatch.c', 'vka_spv_bcast.c'))], check=True)

    @classmethod
    def tearDownClass(cls): cls.t.cleanup()

    def patch(self, text, flags=1, run_hb=False):
        d = self.d; (d / 'a.txt').write_text(text)
        subprocess.run(['spirv-as', '--target-env', 'spv1.3', d / 'a.txt', '-o', d / 'a.spv'], check=True)
        subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', d / 'a.spv'], check=True)
        cmd = [d / 't', str(flags), d / 'a.spv', d / 'b.spv'] + (['hb'] if run_hb else [])
        n = int(subprocess.run(cmd, capture_output=True, text=True, check=True).stdout)
        if not n: return 0, None
        for env in ('vulkan1.1', 'vulkan1.3'):
            subprocess.run(['spirv-val', '--target-env', env, d / 'b.spv'], check=True)
        dis = subprocess.run(['spirv-dis', '--no-color', '--raw-id', d / 'b.spv'], capture_output=True, text=True, check=True).stdout
        return n, dis

    def verify_match_any(self, text, new, two, sizes):
        self.assertNotIn('OpGroupNonUniformShuffle', new, 'dead shuffles must be eliminated')
        self.assertNotIn('OpGroupNonUniformBroadcast ', new, 'dead broadcasts must be eliminated')
        rnd = random.Random(7)
        for size in sizes:
            actives, value_sets = lane_patterns(size, rnd)
            for on in actives:
                for a, b in value_sets:
                    got, _ = run_subgroup(new, on, size, a, b)
                    for i in on:
                        want = sum(1 << (j & 31) for j in on if (j >> 5) == (i >> 5) and a[j] == a[i] and (not two or b[j] == b[i]))
                        self.assertEqual(got[i], want, f'MATCH.ANY mismatch size={size} lane={i} on={on[:8]}')

    def verify_match_all(self, new, two, sizes):
        self.assertNotIn('OpGroupNonUniformShuffle', new, 'dead shuffles must be eliminated')
        rnd = random.Random(13)
        for size in sizes:
            actives, value_sets = lane_patterns(size, rnd)
            for on in actives:
                for a, b in value_sets:
                    got_rd, got_pred = run_subgroup(new, on, size, a, b)
                    for i in on:
                        warp_on = [j for j in on if (j >> 5) == (i >> 5)]
                        act_mask = sum(1 << (j & 31) for j in warp_on)
                        same_mask = sum(1 << (j & 31) for j in warp_on if a[j] == a[i] and (not two or b[j] == b[i]))
                        want_pred = int(same_mask == act_mask)
                        want_rd = same_mask if want_pred else 0
                        self.assertEqual(got_pred[i], want_pred, f'MATCH.ALL pred mismatch size={size} lane={i}')
                        self.assertEqual(got_rd[i], want_rd, f'MATCH.ALL rd mismatch size={size} lane={i}')

    def test_match_any_wide_32_and_64bit(self):
        """Wide 64/128-lane MATCH.ANY for 32-bit and 64-bit values, both Vote and ballot-only, wave32/64/128."""
        for two in (False, True):
            for flags in (0, 1):
                for flip in (0, 7):
                    text = module(two=two, flip=flip, or_zero=(flip == 7))
                    n, new = self.patch(text, flags=flags)
                    self.assertEqual(n, 1)
                    if flags & 1: self.assertIn('OpGroupNonUniformAllEqual', new)
                    else: self.assertNotIn('OpGroupNonUniformAllEqual', new)
                    self.verify_match_any(text, new, two, (32, 64, 128))

    def test_match_any_narrow_and_capability_injection(self):
        """32-lane bare-constant shuffles WITHOUT GroupNonUniformBallot, GroupNonUniformVote, v4uint, or lane builtin."""
        for two in (False, True):
            text = module(two=two, narrow=True, with_ballot=False, with_v4=False)
            n, new = self.patch(text, flags=3)   # VKA_MATCH_VOTE | VKA_MATCH_WAVE32
            self.assertEqual(n, 1)
            self.assertIn('OpCapability GroupNonUniformBallot', new)
            self.assertIn('OpCapability GroupNonUniformVote', new)
            self.verify_match_any(text, new, two, (32,))

    def test_match_any_after_half_bcast(self):
        """half_bcast-lowered OpSelect((lane & ~31) != 0, Broadcast(32+k), Broadcast(k)) chains are ALSO recognized and eliminated."""
        for two in (False, True):
            text = module(two=two, flip=5)
            n, new = self.patch(text, flags=1, run_hb=True)
            self.assertEqual(n, 1)
            self.verify_match_any(text, new, two, (32, 64))

    def test_signed_lane_builtin(self):
        """Modules declaring SubgroupLocalInvocationId as signed int pass spirv-val cleanly."""
        text = module(two=True, signed_lane=True)
        n, new = self.patch(text, flags=1)
        self.assertEqual(n, 1)
        self.verify_match_any(text, new, True, (32, 64, 128))

    def test_match_all_fast_path_wave32_64_128(self):
        """MATCH.ALL uses single-instruction OpGroupNonUniformAllEqual on wave32 and bounded per-warp peel on wave64/128."""
        for two in (False, True):
            # Wave32 with Vote: 1-instruction OpGroupNonUniformAllEqual, zero BroadcastFirst loops!
            text32 = module(two=two, narrow=True, match_all=True)
            n, new32 = self.patch(text32, flags=3)
            self.assertEqual(n, 1)
            self.assertIn('OpGroupNonUniformAllEqual', new32)
            self.assertNotIn('OpGroupNonUniformBroadcastFirst', new32, 'wave32 MATCH.ALL needs no loop')
            self.verify_match_all(new32, two, (32,))
            # Wave64/128 with Vote (and ballot-only): exact per-warp semantics (warp 0 uniform + warp 1 divergent!)
            for flags in (0, 1):
                text64 = module(two=two, match_all=True, signed_lane=(flags == 0))
                n, new64 = self.patch(text64, flags=flags)
                self.assertEqual(n, 1)
                self.verify_match_all(new64, two, (32, 64, 128))

    def test_others_left_alone(self):
        for text in (
            module(lanes=[*range(31), 30]),
            module(lanes=[1, 0, *range(2, 32)]),
            module(lanes=range(31)),
            module(odd=7),
            module(True, odd=7),
        ):
            self.assertEqual(self.patch(text, flags=1)[0], 0)


if __name__ == '__main__':
    unittest.main()
