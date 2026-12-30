"""The Vulkan library's warp_reduces (spv_reduce.py): the translator's REDUX (InstEmitAmpereTensor.cs ARedux: 32 subgroup shuffles, each lane's value combined when the
lane is active) as the device's own reduction. The fixture is a compute shader with that code for each operation. main runs before and after over the 64 lanes of a
subgroup (two warps) in step, with every lane active, some of them and one alone; every active lane gets the same result, and a chain that is no such reduction (a lane left
out, another value's shuffle, a wrong start value) stays as it is."""
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: E702 (its folders)
from spv_locals import promote_locals
from spv_module import (BUILTIN_SUBGROUP_LOCAL_INVOCATION_ID, Module, OP_ACCESS_CHAIN, OP_BITCAST, OP_COMPOSITE_EXTRACT,
                        OP_CONSTANT_COMPOSITE, OP_COPY_OBJECT, OP_EXT_INST, OP_GROUP_NON_UNIFORM_SHUFFLE, OP_LOAD, OP_SELECT, OP_STORE,
                        OP_VARIABLE, SC_INPUT)
from spv_reduce import warp_reduces

M = 0xffffffff
sg = lambda v: v - (1 << 32) if v >> 31 else v
OPS = {'and': ('uint', 'acc & v', '~0u', lambda a, b: a & b), 'or': ('uint', 'acc | v', '0u', lambda a, b: a | b), 'xor': ('uint', 'acc ^ v', '0u', lambda a, b: a ^ b),
       'sum': ('uint', 'acc + v', '0u', lambda a, b: a + b & M), 'umin': ('uint', 'min(acc, v)', '~0u', min), 'umax': ('uint', 'max(acc, v)', '0u', max),
       'smin': ('int', 'min(acc, v)', '0x7fffffff', lambda a, b: min(a, b, key=sg)), 'smax': ('int', 'max(acc, v)', '(-0x7fffffff - 1)', lambda a, b: max(a, b, key=sg))}


def source(op, lanes=range(32), other=None, start=None):
    t, expr, ident, _ = OPS[op]
    s = f'''#version 450
#extension GL_KHR_shader_subgroup_ballot : require
#extension GL_KHR_shader_subgroup_shuffle : require
layout(local_size_x = 64) in;
layout(set = 0, binding = 0, std430) buffer Io {{ uint w[]; }} io;
void main()
{{
    float f = uintBitsToFloat(io.w[gl_SubgroupInvocationID]), g = f + 1.0;
    uint act = mix(subgroupBallot(true).x, subgroupBallot(true).y, (gl_SubgroupInvocationID & 32u) != 0u);
'''
    last = None
    for lane in lanes:   # (each value a local written once, which promote_locals makes a plain value: the translator's code)
        ix = 'gl_SubgroupInvocationID & ~31u' + (f' | {lane}u' if lane else '')
        s += f'    {t} v{lane} = floatBitsTo{t.capitalize()}(subgroupShuffle({"g" if lane == other else "f"}, {ix}));\n'
        bit = f'((act >> {lane}u) & 1u) != 0u' if lane else '(act & 1u) != 0u'
        first, step = last is None, expr.replace('acc', f'a{last}').replace('v', f'v{lane}')
        s += f'    {t} a{lane} = mix({start or ident}, v{lane}, {bit});\n' if first else f'    {t} a{lane} = mix(a{last}, {step}, {bit});\n'
        last = lane
    return s + ('    io.w[64u + gl_SubgroupInvocationID] = uint(a%d);\n}\n' % last)


def build(d, src):
    (d / 's.comp').write_text(src)
    r = subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.1', str(d / 's.comp'), '-o', str(d / 's.spv')], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    m = Module((d / 's.spv').read_bytes()); promote_locals(m)
    before = Module(m.data()); n = warp_reduces(m); (d / 'r.spv').write_bytes(m.data())
    return before, Module(m.data()), n, subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', str(d / 'r.spv')], capture_output=True, text=True)


def shuffles(m): return sum(x[0] & 0xffff == OP_GROUP_NON_UNIFORM_SHUFFLE for x in m.ins)


def run(m, words, active):
    """main (one block) over the active lanes of a 64-lane subgroup in step → {lane: its result}"""
    red = {349: lambda a, b: a + b & M, 353: OPS['smin'][3], 354: min, 356: OPS['smax'][3], 357: max, 359: OPS['and'][3], 360: OPS['or'][3], 361: OPS['xor'][3]}
    ext = {38: min, 39: OPS['smin'][3], 41: max, 42: OPS['smax'][3]}
    two = {128: red[349], 194: lambda a, b: a >> b, 197: red[360], 198: red[361], 199: red[359], 170: lambda a, b: a == b, 171: lambda a, b: a != b,
           129: lambda a, b: hash((a, b)) & M}   # (OpFAdd: another value, whichever)
    lane_id = m.builtin_var(SC_INPUT, BUILTIN_SUBGROUP_LOCAL_INVOCATION_ID)[0]
    glob = {i: v[0] for i, (_, v) in m.consts.items()}
    for x in m.ins:
        if x[0] & 0xffff in (41, 42): glob[x[2]] = x[0] & 0xffff == 41
        elif x[0] & 0xffff == OP_CONSTANT_COMPOSITE: glob[x[2]] = tuple(glob[c] for c in x[3:])
    val = {n: dict(glob) for n in active}; out = {}
    a, e = m.function_range(m.entry_function())
    for x in m.ins[a + 2:e - 1]:
        op = x[0] & 0xffff
        if op == OP_STORE: out = {n: val[n][x[2]] for n in active}; continue
        if op == OP_VARIABLE: continue
        prev = {n: val[n].get(x[4]) for n in active} if op == OP_GROUP_NON_UNIFORM_SHUFFLE else None
        if op in red: got = {n: val[n][x[5]] for n in active}
        for n in active:
            v = val[n]
            if op == OP_ACCESS_CHAIN: r = ('w', v[x[-1]] if x[-1] in v else None)
            elif op == OP_LOAD: r = n if x[3] == lane_id else words[n]
            elif op in (OP_BITCAST, OP_COPY_OBJECT): r = v[x[3]]
            elif op == 339: r = tuple(sum(1 << k for k in range(32) if 32 * w + k in active) for w in range(4))   # OpGroupNonUniformBallot
            elif op == OP_COMPOSITE_EXTRACT: r = v[x[3]][x[4]]
            elif op == OP_SELECT: r = v[x[4]] if v[x[3]] else v[x[5]]
            elif op == OP_GROUP_NON_UNIFORM_SHUFFLE: r = prev.get(v[x[5]], 0xdeadbeef ^ n)   # a lane that is not active: anything
            elif op == OP_EXT_INST: r = ext[x[4]](v[x[5]], v[x[6]])
            elif op in red:
                size = glob[x[6]] if x[4] == 3 else 64
                lanes = [got[k] for k in active if k // size == n // size]; r = lanes[0]
                for k in lanes[1:]: r = red[op](r, k)
            elif op in two: r = two[op](v[x[3]], v[x[4]])
            else: raise AssertionError(f'opcode {op}')
            v[x[2]] = r
    return out


@unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('spirv-val'), 'needs glslang and SPIRV-Tools')
class WarpReduces(unittest.TestCase):
    def test_every_operation(self):
        rnd = random.Random(1)
        for op, (_, _, _, fold) in OPS.items():
            with self.subTest(op), tempfile.TemporaryDirectory() as t:
                before, after, n, val = build(Path(t), source(op))
                self.assertEqual((n, val.returncode), (1, 0), val.stdout)
                self.assertEqual((shuffles(before), shuffles(after)), (32, 0))
                for active in [list(range(64)), [5], [40], *([k for k in range(64) if rnd.random() < p] for p in (.1, .3, .5, .9) for _ in range(4))]:
                    words = [rnd.choice((0, 1, M, 0x7fffffff, 0x80000000, rnd.getrandbits(32))) for _ in range(64)]
                    want = {}
                    for k in active:
                        same = [words[j] for j in active if j // 32 == k // 32]; want[k] = same[0]
                        for w in same[1:]: want[k] = fold(want[k], w)
                    self.assertEqual(run(before, words, active), want, 'the evaluator')
                    self.assertEqual(run(after, words, active), want, f'{op} {active}')

    def test_left_alone(self):
        for what, src in {'a lane left out': source('sum', [*range(17), *range(18, 32)]), 'another value': source('umax', other=9), 'another start': source('umin', start='7u'),
                          'half a warp': source('or', range(16))}.items():
            with self.subTest(what), tempfile.TemporaryDirectory() as t:
                before, after, n, _ = build(Path(t), src)
                self.assertEqual(n, 0); self.assertEqual(after.data(), before.data())


if __name__ == '__main__':
    unittest.main()
