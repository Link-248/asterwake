# MIT License
#
# Copyright © 2022 Collabora, Ltd.
# Copyright © 2023 Collabora, Ltd.
#
# Permission is hereby granted, free of charge, to any person obtaining a
# copy of this software and associated documentation files (the "Software"),
# to deal in the Software without restriction, including without limitation
# the rights to use, copy, modify, merge, publish, distribute, sublicense,
# and/or sell copies of the Software, and to permit persons to whom the
# Software is furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
# FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
# DEALINGS IN THE SOFTWARE.
# SPDX-License-Identifier: MIT

"""Maxwell control flow, memory and atomic rules, run on values: each program is translated as a compute shader and its SPIR-V interpreted."""
import itertools
import json
import math
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests')]; import prepare  # noqa: E702 (its folders)
import test_dmsh_indexed_interp as fixture
from test_dmsh_maxwell_rules import MASK, PT, RZ, i20, select, signed, unpack_predicates, word
import spv_mesh_run as spirv
from spv_caps import formatless_storage_caps
from spv_module import Module

EXIT = 0xe30000000007000f
STORAGE = 0x1010   # c0[0x110]: the storage buffer's address; its word 4 with 64-byte alignment
SINK = 48          # the shared word (byte address / 4) a program leaves results at


class Env(spirv.Env):
    """The interpreter's workgroup over given constants and memory. between: what other invocations store right before each compare-and-swap."""
    def __init__(self, mod, constants, storage=(), between=()):
        super().__init__(mod, 0, 0, {}, {})
        self.constants, self.storage, self.between, self.swaps, self.seen = constants, dict(storage), iter(between), 0, None

    def cb(self, name, row, comp):
        return self.constants.get((name.split('_')[1], row * 4 + comp), 0)

    def sb(self, name, index):
        return self.storage.get(index, 0)


ATOMICS = {'IAdd': lambda a, b: a + b, 'And': lambda a, b: a & b, 'Or': lambda a, b: a | b, 'Xor': lambda a, b: a ^ b, 'Exchange': lambda a, b: b,
           'UMin': min, 'UMax': max, 'SMin': lambda a, b: min(a, b, key=signed), 'SMax': lambda a, b: max(a, b, key=signed)}


def half(h):
    return spirv.f2b(struct.unpack('<e', struct.pack('<H', h))[0])


def to_half(b):
    x = spirv.b2f(b)
    try: return struct.unpack('<H', struct.pack('<e', x))[0]
    except OverflowError: return 0x7c00 | b >> 16 & 0x8000


class Lane(spirv.Lane):
    def gv(self, vid):   # the translator's own output declares a storage buffer in the Uniform class (BufferBlock)
        p = super().gv(vid)
        return spirv.Ptr('sb', p.key, p.path) if re.match('[a-z]p_s', self.mod.names.get(vid, '')) else p

    def load(self, p, tid):   # the support buffer's scales are 1
        if p.mem == 'cb' and self.mod.names.get(p.key) == 'support_buffer' and self.mod.types[tid][0] == 'OpTypeFloat': return spirv.f2b(1.0)
        return super().load(p, tid)

    def store(self, p, v):
        if p.mem == 'sb': self.env.storage[p.path[1]] = v
        else: super().store(p, v)

    def exec(self, op, a):
        if op == 'OpAtomicLoad':
            return self.load(self.v(a[1]), a[0])
        if op == 'OpAtomicCompareExchange':
            p, new, compare = self.v(a[1]), self.v(a[5]), self.v(a[6])
            self.env.swaps += 1
            if self.env.swaps % 2 == 0:   # the loop reads the word with a swap of 0 for 0, then tries its own
                other = next(self.env.between, None)
                if other is not None: self.store(p, other); self.env.seen = other
            old = self.load(p, a[0])
            if old == compare: self.store(p, new)
            return old
        if op.startswith('OpAtomic'):
            p, old = self.v(a[1]), self.load(self.v(a[1]), a[0])
            self.store(p, ATOMICS[op[8:]](old, self.v(a[4])) & MASK)
            return old
        if op == 'OpExtInst' and a[2] in ('SClamp', 'UClamp'):
            v, low, high = (signed(self.v(x), 32) if a[2] == 'SClamp' else self.v(x) for x in a[3:6])
            return min(max(v, low), high) & MASK
        if op == 'OpExtInst' and a[2] == 'UnpackHalf2x16':
            v = self.v(a[3]); return half(v & 0xffff), half(v >> 16)
        if op == 'OpExtInst' and a[2] == 'PackHalf2x16':
            v = self.v(a[3]); return to_half(v[0]) | to_half(v[1]) << 16
        return super().exec(op, a)


def execute(mod, constants, storage=(), between=()):
    """→ ({shared word: value}, {storage word: value}, the last value of between that was stored)"""
    env = Env(mod, constants, storage, between)
    for _ in Lane(env, 0).run(): pass
    return {path[0]: v for (_, path), v in env.shared.items()}, env.storage, env.seen


def translate(programs, stage='cs', **job):
    """[code words] → [(the module, its assembly)], and what the translator printed"""
    return translate_jobs([(code, stage, job) for code in programs])


def translate_jobs(programs, rewrite=None, target='vulkan1.1'):
    """Translate a batch of (code, stage, options) jobs in a single invocation."""
    with tempfile.TemporaryDirectory() as directory:
        p, jobs = Path(directory), []
        for i, (code, stage, job) in enumerate(programs):
            (p/f'k{i}.bin').write_bytes(code if isinstance(code, bytes) else fixture.maxwell_pack(code))
            jobs.append(dict(dict(key=f'k{i}', stage=stage, code=str(p/f'k{i}.bin'), local=[1, 1, 1], shared=256, ssbo_align=64, tex={}, img={}, attr={}, fout={}, debug=False), **job))
        (p/'jobs.json').write_text(json.dumps(jobs))
        run = subprocess.run([fixture.XLATE, str(p/'jobs.json'), directory], capture_output=True, text=True)
        if run.returncode: raise AssertionError(run.stdout + run.stderr)
        out = []
        for i in range(len(programs)):
            module = Module((p/f'k{i}.spv').read_bytes())
            changed = rewrite(module) if rewrite else False
            if formatless_storage_caps(module) or changed:
                (p/f'k{i}.spv').write_bytes(module.data())   # as the Android build does
            check = subprocess.run([fixture.VAL, '--target-env', target, str(p/f'k{i}.spv')], capture_output=True, text=True)
            if check.returncode: raise AssertionError(f'program {i}: {check.stdout + check.stderr}')
            asm = subprocess.check_output([fixture.DIS, '--raw-id', str(p/f'k{i}.spv')], text=True)
            out.append((spirv.Module(asm), asm))
        return out, run.stdout + run.stderr


def load_c3(n=4):
    return [fixture.maxwell_mov_c(4 + i, 3, i) for i in range(n)]


def sts(reg, index, size=4):
    return word(0xef58, reg, RZ, (20, 24, index * 4), (48, 3, size))


def c3(words):
    return {('c3', i): w for i, w in enumerate(words)}


# ---- control flow ----

FLOW = dict(BRA=0xe240, PEXIT=0xe230, CAL=0xe260, PRET=0xe270, PLONGJMP=0xe280, SSY=0xe290, PBK=0xe2a0, PCNT=0xe2b0, EXIT=0xe300, LONGJMP=0xe310, RET=0xe320, BRK=0xe340, CONT=0xe350, SYNC=0xf0f8)
PUSH = dict(SSY='SYNC', PBK='BRK', PCNT='CONT', PLONGJMP='LONGJMP', PRET='RET', PEXIT='EXIT')


def assemble(program):
    """[(op, label or number, predicate, inverted)] → words. MARK n: R0 = R0 * 7 + n. DEC: R1 -= 1, P0 = R1 != 0, and the zero flag says R1 == 0"""
    slots, labels = [], {}
    for op, arg, *pred in program:
        if op == 'LABEL': labels[arg] = len(slots); continue
        if op == 'MARK': slots += [(word(0x3838, 0, 0, *i20(7)), None), (word(0x3810, 0, 0, *i20(arg)), None)]   # IMUL, IADD
        elif op == 'DEC': slots += [(word(0x3810, 1, 1, *i20(-1), (47, 1, 1)), None), (word(0x3660, 7, 1, (20, 19, 0), (39, 3, PT), (49, 3, 5)), None)]
        else:
            p, inverted, ccc = (pred + [PT, 0, 15][len(pred):])
            slots.append((FLOW[op] << 48 | p << 16 | inverted << 19 | ccc, arg))
    at = lambda i: 8 * (i + i // 3 + 1)
    end = [sts(0, SINK), EXIT]
    labels['END'] = len(slots)
    slots += [(w, None) for w in end]
    code = []
    for i, (w, target) in enumerate(slots):
        code.append(w if target is None else w | (at(labels[target]) - at(i) - 8 & 0xffffff) << 20)
    return code


def simulate(program, predicates, count, limit=1000):
    """The program's R0, from the instructions' definitions: one stack of (kind, target); a pop discards what lies above the entry of its kind."""
    labels = {arg: i for i, (op, arg, *_) in enumerate(program) if op == 'LABEL'} | {'END': len(program)}
    p = [predicates >> i & 1 for i in range(7)] + [1]
    r0, r1, zero, pc, stack = 0, count, False, 0, []
    for _ in range(limit):
        if pc == len(program): return r0
        op, arg, *pred = program[pc]
        pc += 1
        if op == 'LABEL': continue
        if op == 'MARK': r0 = r0 * 7 + arg & MASK; continue
        if op == 'DEC': r1 = r1 - 1 & MASK; zero = r1 == 0; p[0] = int(r1 != 0); continue
        q, inverted, ccc = pred + [PT, 0, 15][len(pred):]
        if op in PUSH: stack.append((PUSH[op], arg)); continue
        if not p[q] ^ inverted or not {15: True, 2: zero, 5: not zero}[ccc]: continue
        if op == 'BRA': pc = labels[arg]
        elif op == 'CAL': stack.append(('RET', pc)); pc = labels[arg]
        elif op == 'EXIT' and not any(kind == 'EXIT' for kind, _ in stack): return None
        else:
            while True:
                kind, target = stack.pop()
                if kind == op: break
            pc = labels.get(target, target)
    raise AssertionError('does not end')


L, M = (lambda name: ('LABEL', name)), (lambda n: ('MARK', n))
PROGRAMS = {
    'if': [('SSY', 'join'), ('BRA', 'else', 1), M(1), ('SYNC', None), L('else'), M(2), ('SYNC', None), L('join'), M(3)],
    'nested': [('SSY', 'join'), ('BRA', 'else', 1, 1), ('SSY', 'inner'), ('BRA', 'x', 2), M(1), ('SYNC', None), L('x'), M(4), ('SYNC', None), L('inner'), M(5), ('SYNC', None),
               L('else'), M(2), ('SYNC', None), L('join'), M(3)],
    'conditional sync': [('SSY', 'join'), M(1), ('SYNC', None, 1), M(2), ('SYNC', None, 2, 1), M(3), ('SYNC', None), L('join'), M(4)],
    'one sync, two targets': [('BRA', 'b', 1), ('SSY', 'one'), M(1), ('BRA', 'pop'), L('b'), ('SSY', 'two'), M(2), L('pop'), M(3), ('SYNC', None),
                              L('one'), M(4), ('BRA', 'END'), L('two'), M(5)],
    'conditional sync, two targets': [('BRA', 'b', 1), ('SSY', 'one'), M(1), ('BRA', 'pop'), L('b'), ('SSY', 'two'), M(2), L('pop'), M(3), ('SYNC', None, 2), M(6),
                                      ('SYNC', None), L('one'), M(4), ('BRA', 'END'), L('two'), M(5)],
    'one sync, two targets, in a loop': [('PBK', 'out'), L('top'), ('BRA', 'b', 1), ('BRA', 'b', 0, 1), ('SSY', 'one'), M(1), ('BRA', 'pop'), L('b'), ('SSY', 'two'), M(2),
                                         L('pop'), M(3), ('SYNC', None), L('one'), M(4), L('two'), M(5), ('DEC', 0), ('BRA', 'top', 0), ('BRK', None), L('out')],
    'loop': [('PBK', 'out'), L('top'), M(1), ('BRK', None, 1), M(2), ('DEC', 0), ('BRA', 'top', 0), ('BRK', None), L('out'), M(3)],
    'continue': [('PBK', 'out'), L('top'), ('PCNT', 'next'), M(1), ('CONT', None, 2), M(2), ('CONT', None), L('next'), ('DEC', 0), ('BRA', 'top', 0), ('BRK', None), L('out'), M(3)],
    'break from an if': [('PBK', 'out'), L('top'), ('SSY', 'join'), ('BRA', 'x', 1), M(1), ('SYNC', None), L('x'), M(2), ('BRK', None, 2), ('SYNC', None),
                         L('join'), M(4), ('DEC', 0), ('BRA', 'top', 0), ('BRK', None), L('out'), M(5)],
    'long jump': [('PLONGJMP', 'out'), M(1), ('SSY', 'join'), ('BRA', 'x', 1), M(2), ('SYNC', None), L('x'), M(3), ('LONGJMP', None, 2), ('SYNC', None),
                  L('join'), M(4), ('LONGJMP', None), L('out'), M(5)],
    'long jump out of a loop': [('PLONGJMP', 'out'), ('PBK', 'brk'), L('top'), M(1), ('LONGJMP', None, 1), ('DEC', 0), ('BRA', 'top', 0), ('BRK', None), L('brk'), M(2),
                                ('LONGJMP', None), L('out'), M(3)],
    'branch on a code': [L('top'), M(1), ('DEC', 0), ('BRA', 'top', PT, 0, 5), M(2)],
    'break on a code': [('PBK', 'out'), L('top'), M(1), ('DEC', 0), ('BRK', None, PT, 0, 2), M(2), ('BRA', 'top'), L('out'), M(3)],
    'sync on a code, two targets': [('DEC', 0), ('BRA', 'b', 1), ('SSY', 'one'), M(1), ('BRA', 'pop'), L('b'), ('SSY', 'two'), M(2), L('pop'), M(3), ('SYNC', None, PT, 0, 2), M(6),
                                    ('SYNC', None), L('one'), M(4), ('BRA', 'END'), L('two'), M(5)],
    'exit': [M(1), ('EXIT', None, 1), M(2)],
    'exit on a code': [M(1), ('DEC', 0), ('EXIT', None, PT, 0, 2), M(2)],
    'pushed exit': [('PEXIT', 'back'), M(1), ('SSY', 'join'), ('BRA', 'x', 1), M(2), ('SYNC', None), L('x'), M(3), ('EXIT', None, 2), ('SYNC', None), L('join'), M(4), ('EXIT', None),
                    L('back'), M(5), ('EXIT', None, 1), M(6)],
    'pushed exit out of a loop': [('PEXIT', 'out'), ('PBK', 'brk'), L('top'), M(1), ('EXIT', None, 1), ('DEC', 0), ('BRA', 'top', 0), ('BRK', None), L('brk'), M(2), ('EXIT', None, PT, 0, 2),
                                  M(6), ('EXIT', None), L('out'), M(3)],
    'one exit, two pushed': [('BRA', 'b', 1), ('PEXIT', 'one'), M(1), ('BRA', 'pop'), L('b'), ('PEXIT', 'two'), M(2), L('pop'), M(3), ('EXIT', None, 2), M(6), ('EXIT', None),
                             L('one'), M(4), ('BRA', 'END'), L('two'), M(5)],
    'exits pushed twice': [('PEXIT', 'last'), ('PEXIT', 'first'), M(1), ('EXIT', None), L('first'), M(2), ('EXIT', None), L('last'), M(3)],
    'call': [M(1), ('CAL', 'f'), M(2), ('CAL', 'f'), ('BRA', 'END'), L('f'), M(3), ('RET', None, 1), M(4), ('RET', None)],
    'pushed return': [('PRET', 'back'), M(1), ('SSY', 'join'), ('BRA', 'x', 1), M(2), ('SYNC', None), L('x'), M(3), ('RET', None, 2), ('SYNC', None), L('join'), M(4), ('RET', None),
                      L('back'), M(5)],
    'one return, two pushed': [('BRA', 'b', 1), ('PRET', 'one'), M(1), ('BRA', 'pop'), L('b'), ('PRET', 'two'), M(2), L('pop'), M(3), ('RET', None, 2), M(6), ('RET', None),
                               L('one'), M(4), ('BRA', 'END'), L('two'), M(5)],
    'pushed return in a call': [('CAL', 'f'), M(1), ('BRA', 'END'), L('f'), M(2), ('PRET', 'back'), M(3), ('RET', None), L('back'), M(4), ('RET', None, 1), M(5), ('RET', None)],
    'return on a code': [M(1), ('DEC', 0), ('CAL', 'f'), M(2), ('BRA', 'END'), L('f'), M(3), ('RET', None, PT, 0, 2), M(4), ('RET', None)],
}


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Flow(unittest.TestCase):
    def test_paths(self):
        # R0 = 0, R1 = c3[0] (the loop's count), P1.. = c3[1]
        start = [fixture.maxwell_mov_c(1, 3, 0), fixture.maxwell_mov_c(6, 3, 1), word(0x5c98, 0, RZ, (20, 8, RZ), (39, 4, 15))] + unpack_predicates(6) + [0x50b0000000070f00]
        self.assertEqual(len(start) % 3, 0)   # whole groups, so that assemble's addresses only move
        modules, log = translate([start + assemble(p) for p in PROGRAMS.values()])
        for (name, program), (mod, _) in zip(PROGRAMS.items(), modules):
            for count, predicates in itertools.product((1, 2, 4), range(0, 8, 2)):
                with self.subTest(program=name, count=count, predicates=predicates):
                    shared, *_ = execute(mod, c3([count, predicates]))
                    self.assertEqual(shared.get(SINK), simulate(program, predicates, count))


    def test_jump_table(self):
        # BRX R2 through a table in c1: IMNMX.U32 bounds the index, SHL and LDC read the word, which leads from the instruction after BRX. The entries repeat one target
        at = lambda i: 8 * (i + i // 3 + 1)
        code = load_c3(1) + [word(0x3820, 2, 4, *i20(3), (39, 3, PT)), word(0x3848, 2, 2, *i20(2)), word(0xef90, 2, 2, (20, 16, 8), (36, 5, 1), (48, 3, 4)), word(0xe250, 0, 2) | 15]
        jump = len(code) - 1
        targets = [len(code) + 3 * i for i in range(3)]
        for i in range(3): code += [word(0x0100, 0, 0, (20, 32, 100 + i), (12, 4, 15)), sts(0, SINK), EXIT]
        table = [0, 0] + [at(targets[i]) - at(jump) - 8 for i in (2, 0, 1, 0)]
        ((mod, _),), log = translate([code], c1=struct.pack('<6i', *table).hex())
        self.assertNotIn('Failed', log)
        for index, want in enumerate((102, 100, 101, 100, 100)):
            with self.subTest(index=index): self.assertEqual(execute(mod, c3([index]) | {('c1', i): v & MASK for i, v in enumerate(table)})[0][SINK], want)


def rounded(value, bits, greatest, mode):
    """An integer → the float of that many fraction bits, exactly rounded: mode 0 to nearest even, 1 down, 2 up, 3 towards 0"""
    x = abs(value)
    shift = max(x.bit_length() - bits - 1, 0)
    x, rest = x >> shift, x & (1 << shift) - 1
    up = (rest * 2 > 1 << shift or rest * 2 == 1 << shift and x & 1) if mode == 0 else rest and mode == (1 if value < 0 else 2)
    x = (x + bool(up)) << shift
    if x > greatest: x = math.inf if mode == 0 or mode == (1 if value < 0 else 2) else greatest
    return math.copysign(x, value) if value else 0.0


class IntegerToFloat(unittest.TestCase):
    def test_every_rounding(self):
        # I2F.F16 from 16 and 32 bits in each direction, and I2F.F32 / .F64 from a pair of registers or constant words
        i2f = lambda d, b, dst, size, sign, mode, constant: word(0x4cb8 if constant else 0x5cb8, d, 0, (8, 2, dst), (10, 2, size), (13, 1, sign), (39, 2, mode), *(((20, 14, b - 4), (34, 5, 3)) if constant else ((20, 8, b),)))
        cases = [(1, size, sign, mode, constant) for size in (1, 2) for sign in (0, 1) for mode in (1, 2, 3) for constant in (0, 1)]
        cases += [(dst, 3, sign, 0, constant) for dst in (2, 3) for sign in (0, 1) for constant in (0, 1)] + [(2, 3, 0, 2, constant) for constant in (0, 1)]
        modules, log = translate([load_c3(2) + [i2f(0, 4, *case), sts(0, SINK), sts(1, SINK + 1), EXIT] for case in cases])
        self.assertNotIn('nvalid', log)
        edges = [(1 << e) + d for e in (0, 10, 11, 12, 15, 16, 24, 25, 31, 32, 53, 54, 63) for d in (-3, -1, 0, 1, 2, 3)] + [65503, 65504, 65505, 65519, 65520, 0, 5 << 29, (1 << 54) + (1 << 30) + 1, (3 << 60) + 1]
        for (dst, size, sign, mode, constant), (mod, _) in zip(cases, modules):
            for v in edges + [-v for v in edges]:
                v &= (1 << 64) - 1
                value = v & (1 << (8 << size)) - 1
                if sign: value = signed(value, 8 << size)
                with self.subTest(to=dst, size=size, sign=sign, mode=mode, constant=constant, value=value):
                    shared = execute(mod, c3([v & MASK, v >> 32]))[0]
                    fraction, greatest, layout = {1: (10, 65504.0, '<e'), 2: (23, (2 - 2.0 ** -23) * 2.0 ** 127, '<f'), 3: (52, sys.float_info.max, '<d')}[dst]
                    want = struct.pack(layout, rounded(value, fraction, greatest, mode))
                    got = struct.pack('<2I', shared[SINK], shared[SINK + 1])
                    self.assertEqual(got[:len(want)].hex(), want.hex())


class IntegerToInteger(unittest.TestCase):
    def test_cut_to_a_small_size(self):
        # I2I from 32 bits: upper bits zero, for signed sizes too; saturated, a signed result keeps its sign. As a console answers (recorded results of I2I.S8.S32 and I2I.S16.S32.SAT)
        cases = [(dst, sign, sat) for dst in (0, 1) for sign in (0, 1) for sat in (0, 1)]
        i2i = lambda dst, sign, sat: word(0x5ce0, 0, 0, (8, 2, dst), (10, 2, 2), (12, 1, sign), (13, 1, 1), (20, 8, 4), (50, 1, sat))
        modules, _ = translate([load_c3(1) + [i2i(*case), sts(0, SINK), EXIT] for case in cases])
        for (dst, sign, sat), (mod, _) in zip(cases, modules):
            bits = 8 << dst; low, high = (-1 << bits - 1, (1 << bits - 1) - 1) if sign else (0, (1 << bits) - 1)
            for v in (0, 1, 0x7f, 0x80, 0xda, 0x7fff, 0x8000, 0xace007da, 0x7fffffff, 0x80000000, MASK):
                want = min(max(signed(v, 32), low), high) & MASK if sat else v & (1 << bits) - 1
                with self.subTest(bits=bits, sign=sign, sat=sat, value=hex(v)): self.assertEqual(hex(execute(mod, c3([v]))[0][SINK]), hex(want))


class KnownNan(unittest.TestCase):
    def test_folded(self):
        # Operands known at translation: FSET .NE and .EQU with a NaN, FADD.SAT of a NaN. A console compares NE ordered (recorded results of FSETP.NE 3 and FSETP.EQU 2) and saturates a NaN to 0
        one = 0x3f800000
        mov = lambda d, v: word(0x0100, d, 0, (12, 4, 15), (20, 32, v))
        fset = lambda cmp: word(0x5800, 0, 4, (20, 8, 5), (39, 3, PT), (48, 4, cmp), (52, 1, 1))
        cases = [(a, b, op, want) for a, b in ((MASK, one), (one, MASK), (MASK, MASK)) for op, want in ((fset(5), 0), (fset(10), one), (word(0x5c58, 0, 4, (20, 8, 5), (50, 1, 1)), 0))]
        cases += [(one, 0, fset(5), one), (one, one, fset(5), 0), (one, one, fset(10), one)]
        modules, _ = translate([[mov(4, a), mov(5, b), op, sts(0, SINK), EXIT] for a, b, op, _ in cases])
        for (a, b, op, want), (mod, _) in zip(cases, modules):
            with self.subTest(a=hex(a), b=hex(b), op=hex(op)): self.assertEqual(hex(execute(mod, {})[0][SINK]), hex(want))


class Vertices(unittest.TestCase):
    def test_out(self):
        # OUT with its stream in a register, an immediate and a constant: 39 emits the vertex, 40 then ends the primitive. The output handle in Ra goes on to Rd, whose value nothing else needs
        header = struct.pack('<5I', 1 | 3 << 5 | 4 << 10, 0, 4 << 24, 6 << 24, 4) + bytes(60)
        kinds = (1, 2, 3)
        programs = [header + fixture.maxwell_pack([word(op, 0, RZ, (20, 8, RZ if op == 0xfbe0 else 0), (39, 2, kind)) for kind in kinds] + [EXIT]) for op in (0xfbe0, 0xf6e0, 0xebe0)]
        ampere = header + bytes(0x80 - len(header)) + b''.join([fixture.ampere_inst(0x324, 0, RZ, [(32, 8, RZ), (78, 2, kind)]) for kind in kinds] + [fixture.ampere_inst(0x94d, 0, 0, [(87, 3, PT)])])
        for _, asm in translate(programs, 'gs')[0] + translate([ampere], 'gs', arch='sm86')[0]:
            self.assertEqual(re.findall('OpEmitVertex|OpEndPrimitive', asm), ['OpEmitVertex', 'OpEndPrimitive', 'OpEmitVertex', 'OpEndPrimitive'])


# ---- memory and atomics ----

ADDRESS = [fixture.maxwell_mov_c(2, 0, 0x44), fixture.maxwell_mov_c(3, 0, 0x45)]   # R2, R3 = the storage buffer's address
OPS = ('add', 'min', 'max', 'inc', 'dec', 'and', 'or', 'xor', 'exchange')
U32, S32, F32, F16X2 = 0, 1, 3, 4


def float_op(op, a, b):
    if op == 'add': return spirv.BIN['OpFAdd'](a, b)
    return (spirv.nmin if op == 'min' else spirv.nmax)(a, b)


def result(op, size, old, b):
    if size == F32: return float_op(op, old, b)
    if size == F16X2: return sum(to_half(float_op(op, half(old >> s & 0xffff), half(b >> s & 0xffff))) << s for s in (0, 16))
    if op == 'inc': return 0 if old >= b else old + 1
    if op == 'dec': return b if old == 0 or old > b else old - 1
    if op in ('min', 'max'): return (min if op == 'min' else max)(old, b, key=(lambda x: signed(x)) if size == S32 else None)
    return ATOMICS[dict(add='IAdd', exchange='Exchange').get(op, op.capitalize())](old, b) & MASK


INTEGERS = ((0, 0), (0, 5), (5, 5), (4, 5), (6, 5), (MASK, 7), (0x80000000, 1), (3, 0), (0x7fffffff, MASK), (0xdeadbeef, 0x12345678))
FLOATS = ((0, 0x3f800000), (0x3f800000, 0xbf800000), (0x80000000, 0), (0xc2280000, 0x42280000), (0x7f800000, 0x3f800000), (0x3dcccccd, 0x3e4ccccd))
HALVES = ((0x3c00bc00, 0x3c003c00), (0, 0x7bff3c00), (0x7bff0400, 0x7bff8400), (0x5640c248, 0x3555b800))


class Atomics(unittest.TestCase):
    def forms(self):
        """(name, op, size, code, where the counter is, whether the old value comes back)"""
        integer = [(op, size) for op in OPS for size in (U32, S32)]
        floats = [(op, size) for op in ('add', 'min', 'max') for size in (F32, F16X2)]
        for op, size in integer + floats:
            n = OPS.index(op)
            for offset in (0, 8, -4):
                yield 'atom', op, size, ADDRESS + [word(0xed00, 0, 2, (20, 8, 5), (28, 20, offset & 0xfffff), (48, 1, 1), (49, 3, size), (52, 4, n)), sts(0, SINK)], offset, True
            if op != 'exchange':
                yield 'red', op, size, ADDRESS + [word(0xebf8, 5, 2, (20, 3, size), (23, 3, n), (28, 20, 4), (48, 1, 1))], 4, False
            if size in (U32, S32):
                for ra, offset in ((RZ, 3), (6, -2)):
                    yield 'atoms', op, size, [word(0xec00, 0, ra, (20, 8, 5), (28, 2, size), (30, 22, offset & 0x3fffff), (52, 4, n)), sts(0, SINK)], ra == 6, True

    def test_values_and_collisions(self):
        forms = list(self.forms())
        # A shared counter starts as R4 (stored first), a storage counter as the buffer's word. R6 = 20: a register address
        modules, log = translate([load_c3() + ([sts(4, 3)] if f[0] == 'atoms' else []) + f[3] + ([word(0xef48, 1, RZ, (20, 24, 12), (48, 3, 4)), sts(1, SINK + 1)] if f[0] == 'atoms' else [])
                                  + [EXIT] for f in forms])
        self.assertNotIn('Invalid', log)
        for (name, op, size, _, where, returns), (mod, asm) in zip(forms, modules):
            for old, b in {F32: FLOATS, F16X2: HALVES}.get(size, INTEGERS):
                for between in ((), (INTEGERS[4][0],), (b, 0)):
                    if between and 'OpAtomicCompareExchange' not in asm: continue
                    with self.subTest(form=name, op=op, size=size, where=where, old=hex(old), b=hex(b), between=between):
                        constants = c3([old, b, 20, 0]) | {('c0', 0x44): STORAGE}
                        index = 4 + where // 4
                        shared, storage, seen = execute(mod, constants, {index: old}, between)
                        seen = old if seen is None else seen
                        final = shared[SINK + 1] if name == 'atoms' else storage[index]
                        self.assertEqual(final, result(op, size, seen, b))
                        if returns: self.assertEqual(shared[SINK], seen)
                        if name != 'atoms': self.assertEqual(set(storage), {index})


class Memory(unittest.TestCase):
    SIZES = {0: (1, False), 1: (1, True), 2: (2, False), 3: (2, True), 4: (4, False), 5: (8, False), 6: (16, False)}

    def test_local_and_shared(self):
        # Store R4.. at R16 + offset with one size, read it back with each size of the same width, over a background of known words
        cases = []
        for (load, store), (size, (n, sign)) in itertools.product(((0xef40, 0xef50), (0xef48, 0xef58)), self.SIZES.items()):
            for offset in (0, 32) + ((n, -n) if n < 16 else ()):
                code = load_c3() + [word(0x0100, 16, 0, (20, 32, 64), (12, 4, 15)), word(0x0100, 17, 0, (20, 32, 0xa5b6c7d8), (12, 4, 15))]
                code += [word(store, 17, RZ, (20, 24, 32 + 4 * i), (48, 3, 4)) for i in range(20)]
                code += [word(store, 4, 16, (20, 24, offset & 0xffffff), (48, 3, size)), word(load, 20, 16, (20, 24, offset & 0xffffff), (48, 3, size))]
                code += [sts(20 + i, SINK + i) for i in range(max(1, n // 4))]
                code += [word(load, 8, RZ, (20, 24, 64 + offset & ~3), (48, 3, 4)), sts(8, SINK + 4), EXIT]
                cases.append((size, n, sign, offset, code))
        modules, log = translate([c[-1] for c in cases])
        self.assertNotIn('Invalid', log)
        words = (0x8182f384, 0x01020304, 0xfffefdfc, 0x7f008000)
        for (size, n, sign, offset, _), (mod, asm) in zip(cases, modules):
            with self.subTest(size=size, offset=offset, shared='Workgroup' in asm):
                shared, *_ = execute(mod, c3(words))
                data = struct.pack('<4I', *words)[:n]
                want = [int.from_bytes(data, 'little', signed=sign) & MASK] if n < 4 else struct.unpack(f'<{n // 4}I', data)
                self.assertEqual([shared[SINK + i] for i in range(len(want))], list(want))
                memory = bytearray(struct.pack('<I', 0xa5b6c7d8))
                memory[offset % 4:offset % 4 + min(n, 4)] = data[:4]
                self.assertEqual(shared[SINK + 4], int.from_bytes(memory, 'little'))

    def test_global(self):
        """LDG and STG, and LD and ST, which take the same address"""
        def access(op, size, r, offset):
            if op in (0xeed0, 0xeed8): return word(op, r, 2, (20, 24, offset & 0xffffff), (45, 1, 1), (48, 3, size))
            return word(op, r, 2, (20, 32, offset & MASK), (52, 1, 1), (53, 3, size), (58, 3, PT))

        cases = [(size, n, sign, offset, ADDRESS + load_c3() + [access(store, size, 4, offset), access(load, size, 20, offset)] + [sts(20 + i, SINK + i) for i in range(max(1, n // 4))] + [EXIT])
                 for load, store in ((0xeed0, 0xeed8), (0x8000, 0xa000)) for size, (n, sign) in self.SIZES.items() for offset in ((16, 16 + n) if n < 16 else (16, 32))]
        modules, log = translate([c[-1] for c in cases])
        self.assertNotIn('not implemented', log)
        words = (0x8182f384, 0x01020304, 0xfffefdfc, 0x7f008000)
        for (size, n, sign, offset, _), (mod, _) in zip(cases, modules):
            with self.subTest(size=size, offset=offset):
                shared, storage, _ = execute(mod, c3(words) | {('c0', 0x44): STORAGE}, {4 + i: 0xa5b6c7d8 for i in range(16)})   # as in Atomics, the address is 16 bytes in
                data = struct.pack('<4I', *words)[:n]
                want = [int.from_bytes(data, 'little', signed=sign) & MASK] if n < 4 else struct.unpack(f'<{n // 4}I', data)
                self.assertEqual([shared[SINK + i] for i in range(len(want))], list(want))
                memory = bytearray(struct.pack('<I', 0xa5b6c7d8) * 16)
                memory[offset:offset + n] = data
                self.assertEqual(struct.pack('<16I', *(storage[4 + i] for i in range(16))), memory)


# ---- surfaces ----

#         dimension's code, coordinates, whether an array
SURFACES = {'1d': (0, 1, 0), '1darray': (2, 1, 1), '2d': (3, 2, 0), '2darray': (4, 2, 1), '3d': (5, 3, 0)}
IMAGE = 0x48   # image 0's handle: c2[0x120]


class ImageLane(Lane):
    """images: {(coordinates): texel}; a load gives four words, an atomic works on the first"""
    def exec(self, op, a):
        texels = self.env.texels
        if op == 'OpImageRead':
            t = texels[tuple(flat(self.v(a[2])))]
            return t[:4] if self.mod.types[a[0]][0] == 'OpTypeVector' else t[0]
        if op == 'OpImageQuerySize': return (256,) * int(self.mod.types[a[0]][1][1])
        if op == 'OpAll': return all(self.v(a[1]))
        if op == 'OpImageTexelPointer':
            return spirv.Ptr('texel', 0, tuple(flat(self.v(a[2]))))
        if op == 'OpAtomicIIncrement' or op == 'OpAtomicIDecrement':
            p = self.v(a[1]); old = self.load(p, a[0]); self.store(p, old + (1 if 'Inc' in op else -1) & MASK); return old
        if op == 'OpImageWrite':
            texels[tuple(flat(self.v(a[1])))] = flat(self.v(a[2])); return None
        return super().exec(op, a)

    def load(self, p, tid):
        return self.env.texels[p.path][0] if p.mem == 'texel' else super().load(p, tid)

    def store(self, p, v):
        if p.mem == 'texel': self.env.texels[p.path] = [v]
        else: super().store(p, v)


class Surfaces(unittest.TestCase):
    """R4.. = the coordinates, R8.. = the data, R12 = the handle; results from R0"""
    COORD, DATA, HANDLE = 4, 8, 12
    PREDICATED = word(0xeb80, 0, 0, (51, 3, PT))   # the form of SUATOM.B with a predicate result, here none
    SIZES = {4: 1, 5: 2, 6: 4}   # .D sizes with whole words: 32, 64 and 128 bits

    def load_raw(self, dim, size, bound): return word(0xeb18 if bound else 0xeb10, 0, 4, (20, 3, size), (33, 3, dim), *self.handle(bound))
    def store_raw(self, dim, size, bound): return word(0xeb38 if bound else 0xeb30, 8, 4, (20, 3, size), (33, 3, dim), *self.handle(bound))
    def load_formatted(self, dim, mask, bound): return word(0xeb08 if bound else 0xeb00, 0, 4, (20, 4, mask), (33, 3, dim), *self.handle(bound))
    def store_formatted(self, dim, mask, bound): return word(0xeb28 if bound else 0xeb20, 8, 4, (20, 4, mask), (33, 3, dim), *self.handle(bound))
    def atomic(self, dim, op, size, bound): return word(0xea00 if bound else 0xea70, 0, 4, (20, 8, 8), (29, 4, op), (33, 3, dim), *((51, 3, size), (36, 13, IMAGE)) if bound else ((36, 3, size), (39, 8, 12)))
    def swap(self, dim, bound): return word(0xeac0, 0, 4, (20, 8, 8), (30, 3, PT), (33, 3, dim), (36, 13, IMAGE)) if bound else word(0xead0, 0, 4, (20, 8, 8), (33, 3, dim), (39, 8, 12))
    def reduce(self, dim, op, bound): return word(0xeb58 if bound else 0xeb50, 8, 4, (24, 3, op), (33, 3, dim), *self.handle(bound))
    def handle(self, bound): return ((36, 13, IMAGE),) if bound else ((39, 8, 12), (49, 2, 0))
    def program(self, code): return load_c3(12) + [fixture.maxwell_mov_c(12, 2, IMAGE)] + [word(0x0100, i, 0, (20, 32, 0xaaaaaaaa), (12, 4, 15)) for i in range(4)] + code + [sts(i, SINK + i) for i in range(4)] + [EXIT]
    JOB = {}

    def run_all(self, cases):
        """cases: (name, instruction, format, words, the image before, R0.. at the end or None, the image after); every program is translated in one run"""
        keys = list(dict.fromkeys((c[1], c[2]) for c in cases))
        modules = {}
        for fmt in dict.fromkeys(k[1] for k in keys):
            codes = [k[0] for k in keys if k[1] == fmt]
            translated, _ = translate([self.program([code]) for code in codes], img={'0': dict(fmt=fmt)}, **self.JOB)
            modules.update({(code, fmt): mod for code, (mod, _) in zip(codes, translated)})
        for name, code, fmt, words, before, results, after in cases:
            with self.subTest(case=name):
                env = Env(modules[code, fmt], c3(words))
                env.texels = {k: list(v) for k, v in before.items()}
                for _ in ImageLane(env, 0).run(): pass
                shared = {path[0]: v for (_, path), v in env.shared.items()}
                if results is not None: self.assertEqual([shared[SINK + i] for i in range(len(results))], results)
                self.assertEqual({k: v[:len(after.get(k, v))] for k, v in env.texels.items()}, after)

    def cases(self):
        """(kind, dimension, whether the handle is in the instruction, R4.., the texel's place)"""
        for (kind, (dim, n, array)), bound in itertools.product(SURFACES.items(), (True, False)):
            at = [11, 12, 13][:n] + [6] * array
            yield kind, dim, bound, at + [0] * (4 - len(at)), tuple([11, 12, 13][:n] + [0] * (n == 1) + [6] * array)

    def test_loads_and_stores(self):
        texel, data, cases = [0x80000001, 2, 3, 4], [0xdeadbeef, 6, 7, 8], []
        for kind, dim, bound, at, where in self.cases():
            for size, n in self.SIZES.items():
                fmt = {1: 'R32Uint', 2: 'R32G32Uint', 4: 'R32G32B32A32Uint'}[n]
                cases += [((kind, bound, size, 'load'), self.load_raw(dim, size, bound), fmt, at + data, {where: texel}, texel[:n] + [0xaaaaaaaa] * (4 - n), {where: texel}),
                          ((kind, bound, size, 'store'), self.store_raw(dim, size, bound), fmt, at + data, {}, None, {where: data[:n]})]
            for mask in (1, 3, 15):
                n = bin(mask).count('1')
                cases += [((kind, bound, mask, 'load mask'), self.load_formatted(dim, mask, bound), 'R32G32B32A32Uint', at + data, {where: texel}, texel[:n] + [0xaaaaaaaa] * (4 - n), {where: texel}),
                          ((kind, bound, mask, 'store mask'), self.store_formatted(dim, mask, bound), 'R32G32B32A32Uint', at + data, {}, None, {where: data[:n]})]
        self.run_all(cases)

    def test_atomics(self):
        cases = []
        for kind, dim, bound, at, where in self.cases():
            for op, size in itertools.product(range(9), (U32, S32)):
                for old, b in INTEGERS if kind == '2d' else INTEGERS[5:7]:
                    cases.append(((kind, bound, OPS[op], size, hex(old), hex(b)), self.atomic(dim, op, size, bound), ('R32Uint', 'R32Sint')[size], at + [b, 0, 0, 0], {where: [old]}, [old],
                                  {where: [result(OPS[op], size, old, b)]}))
                    if not bound and self.PREDICATED: cases.append(((kind, 'predicated', OPS[op], size, hex(old), hex(b)), self.PREDICATED | self.atomic(dim, op, size, bound) & (1 << 49) - 1, *cases[-1][2:]))
            cases += [((kind, bound, 'swap', old), self.swap(dim, bound), 'R32Uint', at + [5, 9, 0, 0], {where: [old]}, [old], {where: [new]}) for old, new in ((5, 9), (7, 7))]
            cases += [((kind, bound, 'reduce', OPS[op]), self.reduce(dim, op, bound), 'R32Uint', at + [0xf0000003, 0, 0, 0], {where: [0x3005]}, None, {where: [result(OPS[op], U32, 0x3005, 0xf0000003)]})
                      for op in (0, 1, 2, 5, 6, 7)]
        self.run_all(cases)


# ---- special registers, FCHK ----

class Registers(unittest.TestCase):
    def test_special_registers(self):
        invocation = {'workgroup': (3, 5, 7), 'local': (2, 1, 0)}
        registers = {32: 2 | 1 << 16, 33: 2, 34: 1, 35: 0, 37: 3, 38: 5, 39: 7, 18: 0x3f800000, 30: 0x3f800000, 31: 0x3f800000, 132: 0x10100, 19: 0, 29: 0}
        cases = [(op, sr) for op in (0xf0c8, 0x50c8) for sr in registers]
        modules, _ = translate([[word(op, 0, 0, (20, 8, sr)), sts(0, SINK), EXIT] for op, sr in cases], local=[4, 2, 1])

        class Placed(Lane):
            def load(self, p, tid):
                v = {'WorkgroupId': invocation['workgroup'], 'LocalInvocationId': invocation['local']}.get(self.mod.builtin.get(p.key)) if p.mem == 'in' else None
                return super().load(p, tid) if v is None else spirv.getpath(v, p.path)

        for (op, sr), (mod, _) in zip(cases, modules):
            with self.subTest(op=hex(op), register=sr):
                env = Env(mod, {})
                for _ in Placed(env, 0).run(): pass
                self.assertEqual(next(iter(env.shared.values())), registers[sr])

    def test_addresses(self):
        # AL2P: Ra plus the attribute's address. ISBERD: the vertex's own index
        modules, _ = translate([load_c3(1) + [code, sts(0, SINK), EXIT] for code in (word(0xefa0, 0, 4, (20, 11, 0x84), (44, 3, PT)), word(0xefd0, 0, 4))])
        self.assertEqual([execute(mod, c3([20]))[0][SINK] for mod, _ in modules], [20 + 0x84, 20])

    def test_fchk(self):
        # A quotient a refinement can lose must be reported; one in the middle of the range must not
        middle = [0x3f800000, 0xc0490fdb, 0x42280000, 0x3a83126f, 0x4b189680]
        edge = [0, 0x80000000, 1, 0x007fffff, 0x7f800000, 0x7fc00000, 0x7f7fffff, 0x7e800000]
        forms = [word(0x5c88, 0, 4, (20, 8, 5)), word(0x4c88, 0, 4, (20, 14, 1), (34, 5, 3)), word(0x3888, 0, 4, (20, 19, 0x40490fdb >> 12))]
        modules, _ = translate([load_c3() + [f] + select(0) + [sts(0, SINK), EXIT] for f in forms])
        for i, (mod, _) in enumerate(modules):
            for a, b in itertools.product(middle + edge, repeat=2):
                if i == 2: b = 0x40490000
                with self.subTest(form=i, a=hex(a), b=hex(b)):
                    shared, *_ = execute(mod, c3([a, b, 0, 0]))
                    if a in middle and b in middle + [0x40490000]: self.assertEqual(shared[SINK], 0)
                    elif b in edge or a in edge[:-2]: self.assertEqual(shared[SINK], 1)


class HalfMultiply(unittest.TestCase):
    def test_products(self):
        # F16 operands in both halves, FMZ (39 / 37: 2) making a zero factor's product zero; NaN compares by kind
        values = (0x3c004000, 0x7c000000, 0xc2008000, 0x7e003555, 0x0000fc00)
        forms = [(op, fmz, neg) for op in ('mul', 'fma') for fmz in (0, 2) for neg in (0, 1)]
        code = {'mul': lambda fmz, neg: word(0x5d08, 0, 4, (20, 8, 5), (39, 2, fmz), (31, 1, neg)),
                'fma': lambda fmz, neg: word(0x5d00, 0, 4, (20, 8, 5), (39, 8, 6), (37, 2, fmz), (31, 1, neg))}
        modules, _ = translate([load_c3() + [code[op](fmz, neg), sts(0, SINK), EXIT] for op, fmz, neg in forms])
        kind = lambda h: 'nan' if h & 0x7fff > 0x7c00 else h

        for (op, fmz, neg), (mod, _) in zip(forms, modules):
            for a, b in itertools.product(values, repeat=2):
                with self.subTest(op=op, fmz=fmz, neg=neg, a=hex(a), b=hex(b)):
                    shared, *_ = execute(mod, c3([a, b, 0x3c00c000, 0]))
                    for shift in (0, 16):
                        x, y, z = (half(v >> shift & 0xffff) for v in (a, b, 0x3c00c000))
                        if neg: y ^= 0x80000000
                        if fmz and 0 in (x & 0x7fffffff, y & 0x7fffffff): want = 0 if op == 'mul' else z
                        else: want = spirv.BIN['OpFMul'](x, y) if op == 'mul' else spirv.ext1('Fma', [x, y, z])
                        self.assertEqual(kind(shared[SINK] >> shift & 0xffff), kind(to_half(want)))


# ---- pixel shaders ----

TEXEL = tuple(spirv.f2b(v) for v in (10.0, 20.0, 30.0, 40.0))
HANDLE, HANDLE_WORD = 0x48414e44, 8   # in place of a register's value: texture 0's handle, read from c2[0x20]
OFFSETS = (0x3e2, 0x3c05, 0x04030201, 0x3c3d3e3f, 0xe20000, 0xe20003)
IMAGE_OPERANDS = ('Bias', 'Lod', 'Grad', 'ConstOffset', 'Offset', 'ConstOffsets', 'Sample', 'MinLod')


def flat(v):
    return [x for item in v for x in flat(item)] if isinstance(v, tuple) else [v]


def texture_call(lane, op, a):
    """(operation, coordinates, reference depth or gathered component, {image operand: words}) of an image instruction"""
    rest = [lane.v(x) if x.startswith('%') else x for x in a[2:]]
    if 'Query' in op: return op[7:], [flat(x) for x in rest], None, {}
    coord = flat(rest.pop(0))
    extra = rest.pop(0) if 'Dref' in op or 'Gather' in op else None
    names = [x for x in str(rest.pop(0)).split('|') if x != 'None'] if rest else []
    operands = {}
    for name in sorted(names, key=IMAGE_OPERANDS.index):
        operands[name.replace('Const', '')] = flat(rest.pop(0)) + (flat(rest.pop(0)) if name == 'Grad' else [])
    return op[7:], coord, extra, operands


RESIDENT = 0x5a   # a residency code: only OpImageSparseTexelsResident may read it


class PixelRunner(unittest.TestCase):
    ATTRIBUTE, DX, DY = 1.5, 2.0, -3.0   # the generic attribute at the pixel's centre, and how it changes a pixel to the right and down

    def program(self, code):
        header = bytearray(0x50)
        struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
        header[0x18] = header[0x19] = 0b11111111   # generic attributes 0 and 1: linear on the screen
        struct.pack_into('<I', header, 18 * 4, 0xf)
        return bytes(header) + fixture.maxwell_pack(code + [EXIT])

    COVERAGE = 0b1011   # the samples of the pixel the primitive covers

    def run_pixels(self, codes, constants, helper=False, lane=0, calls=None, resident=True, **job):
        """The first output's four words of each program: R0..R3 at the end"""
        modules, log = translate([self.program(code) for code in codes], 'ps', fout={'0': 'uint'}, **job)
        test = self

        class Fragment(Lane):
            def load(self, p, tid):
                if p.mem != 'in': return super().load(p, tid)
                v = {'HelperInvocation': helper, 'SubgroupLocalInvocationId': lane, 'FragCoord': (0, 0, 0, spirv.f2b(1.0)), 'SampleMask': (test.COVERAGE,)}.get(self.mod.builtin.get(p.key))
                return spirv.getpath((spirv.f2b(test.ATTRIBUTE),) * 4 if v is None else v, p.path)

            def exec(self, op, a):
                if op == 'OpImage': return self.v(a[1])
                if op == 'OpImageSparseTexelsResident': return self.v(a[1]) == RESIDENT
                if op.startswith('OpImage'):
                    calls.append(texture_call(self, op, a))
                    size = 4 if 'QuerySize' not in op else self.mod.types[a[0]][1][1:] and int(self.mod.types[a[0]][1][1])
                    if 'Sparse' in op: return RESIDENT if resident else 0, TEXEL[0] if 'Dref' in op and 'Gather' not in op else TEXEL
                    if 'Dref' in op and 'Gather' not in op: return TEXEL[0]
                    if op in ('OpImageQuerySamples', 'OpImageQueryLevels'): return 8 if 'Samples' in op else 5
                    return TEXEL[:size]
                if op.startswith('OpDPdx') or op.startswith('OpDPdy'): return spirv.f2b(test.DX if 'x' in op else test.DY)
                return super().exec(op, a)

        out = []
        for mod, _ in modules:
            env = Env(mod, constants)
            for _ in Fragment(env, 0).run(): pass
            value = {}
            for _, path, v in env.out: value.update({path[0]: v} if path else dict(enumerate(v)))
            out.append([value[i] for i in range(4)])
        return out, log

    def results(self, mask, values=TEXEL):
        packed = [values[i] for i in range(4) if mask >> i & 1]
        return packed + [0xaaaaaaaa] * (4 - len(packed))


class Pixel(PixelRunner):
    def test_interpolation_at_an_offset(self):
        # The offset word: x in bits 8..11, y in 24..27, in sixteenths of a pixel
        words = [0, 0x100, 0x800, 0x07000000, 0x0f000f00, 0x08000700]
        code = [fixture.maxwell_mov_c(4, 3, 0), word(0xe000, 0, RZ, (28, 10, 0x80), (20, 8, RZ), (39, 8, 4), (52, 2, 2)),
                word(0xe000, 1, RZ, (28, 10, 0x80), (20, 8, RZ), (39, 8, 4)), word(0xe000, 2, RZ, (28, 10, 0x80), (20, 8, RZ), (39, 8, RZ), (52, 2, 1))]
        for at in words:
            with self.subTest(offset=hex(at)):
                x, y = signed(at >> 8, 4) / 16, signed(at >> 24, 4) / 16
                (got,), _ = self.run_pixels([code], c3([at]))
                self.assertEqual([spirv.b2f(v) for v in got[:3]], [self.ATTRIBUTE + self.DX * x + self.DY * y, self.ATTRIBUTE, self.ATTRIBUTE])

    def test_centroid(self):
        """An attribute read only at the centroid is interpolated there; one read at the pixel's centre too stays there"""
        read = lambda location, centroid: word(0xe000, location + 2 * centroid, RZ, (28, 10, 0x80 + 16 * location), (20, 8, RZ), (39, 8, RZ), (52, 2, centroid))
        self.check_centroid([[read(0, 1), read(1, 0)], [read(0, 1), read(1, 0), read(1, 1)], [read(0, 0), read(1, 1)]])

    def check_centroid(self, codes, **job):
        modules, _ = translate([self.program(code) for code in codes], 'ps', fout={'0': 'uint'}, **job)
        for (_, asm), location in zip(modules, (0, 0, 1)):
            self.assertEqual([re.search(rf'OpDecorate {v} Location (\d)', asm)[1] for v in re.findall(r'OpDecorate (%\d+) Centroid', asm)], [str(location)])

    def test_covered(self):
        for helper in (False, True):
            (got,), log = self.run_pixels([[word(0xefe8, 0, RZ, (31, 3, 2), (45, 3, PT))]], {}, helper)
            self.assertEqual((got[0], 'Pixld' in log), (int(not helper), False))

    # The coordinates' registers: c3[0..3], from R4; the second source's: c3[4..7], from R8
    DIMS = {'1d': (0, 1, 0), '1darray': (1, 1, 1), '2d': (2, 2, 0), '2darray': (3, 2, 1), '3d': (4, 3, 0), 'cube': (6, 3, 0), 'cubearray': (7, 3, 1)}

    def sample(self, code, words, kind):
        """R0..R3 and the image instruction of one texture instruction on these registers. Texel offsets (OFFSETS) are constants, as shading languages ask."""
        calls = []
        load = [fixture.maxwell_mov_c(4 + i, 2, HANDLE_WORD) if w == HANDLE else word(0x0100, 4 + i, 0, (20, 32, w), (12, 4, 15)) if w in OFFSETS else fixture.maxwell_mov_c(4 + i, 3, i) for i, w in enumerate(words)]
        clear = [word(0x0100, i, 0, (20, 32, 0xaaaaaaaa), (12, 4, 15)) for i in range(4)]
        (got,), log = self.run_pixels([load + clear + [code]], c3(words), calls=calls, tex={'0': kind})
        self.assertNotRegex(log, 'nvalid|not implemented')
        return got, calls

    def test_tex(self):
        f = spirv.f2b
        for kind, (dim, n, array) in self.DIMS.items():
            for lod, compare, offset, mask in ((0, 0, 0, 15), (0, 0, 1, 5), (1, 0, 0, 10), (2, 0, 0, 7), (3, 0, 1, 8), (0, 1, 0, 1), (1, 1, 1, 1), (3, 0, 0, 3)):
                if kind == '3d' and compare or 'cube' in kind and offset: continue
                a = [3] * array + [f(0.25), f(0.5), f(0.75)][:n]
                b = [f(2.0)] * (lod > 1) + [0x3e2] * offset + [f(0.125)] * compare
                words = (a + [0] * 4)[:4] + (b + [0] * 4)[:4]
                code = word(0xc038, 0, 4, (20, 8, 8), (28, 3, dim), (31, 4, mask), (36, 13, 8), (50, 1, compare), (54, 1, offset), (55, 2, lod))
                with self.subTest(kind=kind, lod=lod, compare=compare, offset=offset):
                    got, calls = self.sample(code, words, kind)
                    self.assertEqual(got, self.results(mask, (TEXEL[0],) * 4 if compare else TEXEL))
                    (op, coord, reference, operands), = calls
                    self.assertEqual([spirv.b2f(x) for x in coord], [0.25, 0.5, 0.75][:n] + [0.0] * (n == 1) + [3.0] * array)
                    self.assertEqual(reference, f(0.125) if compare else None)
                    want = {1: {'Lod': [0]}, 2: {'Bias': [f(2.0)]}, 3: {'Lod': [f(2.0)]}}.get(lod, {})
                    if offset: want['Offset'] = [v & MASK for v in (2, -2, 3)[:n]] + [0] * (n == 1)
                    self.assertEqual(operands, want)

    def test_tex_least_level(self):
        # .LC (58, in a register handle's form 40): the array index's register has the least level in its high half, 8.8 fixed point, and is there without an array too
        f = spirv.f2b
        for kind, (dim, n, array) in self.DIMS.items():
            for lod in (0, 2):
                words = ([0x01800000 | 3 * array, f(0.25), f(0.5), f(0.75)][:n + 1] + [0] * 4)[:4] + [f(2.0), 0, 0, 0]
                code = word(0xc038, 0, 4, (20, 8, 8), (28, 3, dim), (31, 4, 15), (36, 13, 8), (55, 2, lod), (58, 1, 1))
                with self.subTest(kind=kind, lod=lod):
                    got, calls = self.sample(code, words, kind)
                    (op, coord, _, operands), = calls
                    self.assertEqual((got, [spirv.b2f(x) for x in coord]), (self.results(15), [0.25, 0.5, 0.75][:n] + [0.0] * (n == 1) + [3.0] * array))
                    self.assertEqual(operands, {**({'Bias': [f(2.0)]} if lod else {}), 'MinLod': [f(1.5)]})

    def test_tld(self):
        for kind, ms in (('1d', 0), ('2d', 0), ('2darray', 0), ('3d', 0), ('2dms', 1), ('2dmsarray', 1)):
            dim, n, array = self.DIMS[kind.replace('ms', '')]
            for lod, offset, mask in ((0, 0, 15), (1, 0, 6), (1, 1, 9)):
                if ms and (lod or offset): continue
                a = [6] * array + [11, 12, 13][:n]
                b = [2] * lod + [0x3e2] * offset + [5] * ms
                code = word(0xdc38, 0, 4, (20, 8, 8), (28, 3, dim), (31, 4, mask), (35, 1, offset), (36, 13, 8), (50, 1, ms), (55, 1, lod))
                with self.subTest(kind=kind, lod=lod, offset=offset):
                    got, calls = self.sample(code, (a + [0] * 4)[:4] + (b + [0] * 4)[:4], kind)
                    self.assertEqual(got, self.results(mask))
                    op, coord, _, operands = calls[-1]
                    self.assertEqual(coord, [11, 12, 13][:n] + [0] * (n == 1) + [6] * array)
                    want = {'Sample': [5]} if ms else {'Lod': [2 * lod]}
                    if offset: want['Offset'] = [v & MASK for v in (2, -2, 3)[:n]] + [0] * (n == 1)
                    self.assertEqual(operands, want)

    def test_tld4(self):
        f = spirv.f2b
        for kind in ('2d', '2darray', 'cube', 'cubearray'):
            dim, n, array = self.DIMS[kind]
            for component, compare, offset, mask in ((0, 0, 0, 15), (2, 0, 0, 6), (0, 1, 0, 15), (3, 0, 1, 15), (0, 1, 1, 3), (1, 0, 2, 15)):
                if 'cube' in kind and offset: continue
                a = [3] * array + [f(0.25), f(0.5), f(0.75)][:n]
                b = [[], [0x3c05], [0x04030201, 0x3c3d3e3f]][offset] + [f(0.125)] * compare
                code = word(0xc838, 0, 4, (20, 8, 8), (28, 3, dim), (31, 4, mask), (36, 13, 8), (50, 1, compare), (54, 2, offset), (56, 2, component))
                with self.subTest(kind=kind, component=component, compare=compare, offset=offset):
                    got, calls = self.sample(code, (a + [0] * 4)[:4] + (b + [0] * 4)[:4], kind)
                    for op, coord, extra, operands in calls:
                        self.assertEqual([spirv.b2f(x) for x in coord], [0.25, 0.5, 0.75][:n] + [3.0] * array)
                        self.assertEqual(extra, f(0.125) if compare else component)
                    offsets = [signed(x, 32) for call in calls for x in call[3].get('Offset', call[3].get('Offsets', []))]
                    self.assertEqual(offsets, [[], [5, -4], [1, 2, 3, 4, -1, -2, -3, -4]][offset])
                    if offset != 2: self.assertEqual(got, self.results(mask))

    def test_txd(self):
        f = spirv.f2b
        for kind in ('1d', '2d', '2darray'):
            dim, n, array = self.DIMS[kind]
            for offset, mask in ((0, 15), (1, 5)):
                a = ([f(0.25), f(0.5)][:n] + [0xe2 << 16 | 3 * array, 0, 0])[:4]
                gradients = [f(v) for v in (1.0, 2.0, 3.0, 4.0)]
                code = word(0xde38, 0, 4, (20, 8, 8), (28, 3, dim), (31, 4, mask), (35, 1, offset), (36, 13, 8))
                with self.subTest(kind=kind, offset=offset):
                    got, calls = self.sample(code, a + gradients, kind)
                    self.assertEqual(got, self.results(mask))
                    (_, coord, _, operands), = calls
                    self.assertEqual([spirv.b2f(x) for x in coord], [0.25, 0.5][:n] + [0.0] * (n == 1) + [3.0] * array)
                    x, y = (gradients[:2], gradients[2:])
                    if n == 1: x, y = [[gradients[0], 0], [0, 0]], None
                    # Rb: d/dx and d/dy of each coordinate in turn
                    want = [gradients[0], 0, gradients[1], 0] if n == 1 else [gradients[0], gradients[2], gradients[1], gradients[3]]
                    self.assertEqual(operands['Grad'], want)
                    self.assertEqual(operands.get('Offset'), [2, MASK - 1][:n] + [0] * (n == 1) if offset else None)

    def test_queries(self):
        for query, mask, want in ((1, 11, None), (2, 7, [0, 0, 8]), (2, 4, [8]), (2, 5, [0, 8])):
            for kind in ('2d', '2dms'):
                code = word(0xdf48, 0, 4, (22, 6, query), (31, 4, mask), (36, 13, 8))
                if query == 1 and kind == '2dms' or query == 2 and kind == '2d': continue
                with self.subTest(query=query, mask=mask, kind=kind):
                    got, calls = self.sample(code, [1] * 8, kind)
                    if want is None: self.assertEqual(got[:3], [TEXEL[0], TEXEL[1], 5])
                    else: self.assertEqual(got, want + [0xaaaaaaaa] * (4 - len(want)))

    def test_handles_in_registers(self):
        # TEX.B, TLD.B, TLD4.B, TXD.B, TMML(.B) and TXQ.B: the handle leads Rb (TXQ: Ra), and the access is the bound form's
        f = spirv.f2b
        xy = [f(0.25), f(0.5), 0, 0]
        fields = lambda mask, *more: ((20, 8, 8), (28, 3, 2), (31, 4, mask), *more)
        cases = [('tex', word(0xdeb8, 0, 4, *fields(15, (37, 3, 3))), xy + [HANDLE, f(2.0)], ([f(0.25), f(0.5)], None, {'Lod': [f(2.0)]})),
                 ('tex offset', word(0xdeb8, 0, 4, *fields(15, (36, 1, 1))), xy + [HANDLE, 0x3e2], ([f(0.25), f(0.5)], None, {'Offset': [2, MASK - 1]})),
                 ('tex compare', word(0xdeb8, 0, 4, *fields(1, (50, 1, 1))), xy + [HANDLE, f(0.125)], ([f(0.25), f(0.5)], f(0.125), {})),
                 ('tex least level', word(0xdeb8, 0, 4, *fields(15, (40, 1, 1))), [0x01800000] + xy[:2] + [0, HANDLE], ([f(0.25), f(0.5)], None, {'MinLod': [f(1.5)]})),
                 ('tld', word(0xdd38, 0, 4, *fields(15, (55, 1, 1))), [11, 12, 0, 0, HANDLE, 2], ([11, 12], None, {'Lod': [2]})),
                 ('tld4', word(0xdef8, 0, 4, *fields(15, (38, 2, 2))), xy + [HANDLE], ([f(0.25), f(0.5)], 2, {})),
                 ('txd', word(0xde78, 0, 4, (20, 8, 8), (28, 3, 2), (31, 4, 15)), [HANDLE, f(0.25), f(0.5), 0] + [f(v) for v in (1.0, 2.0, 3.0, 4.0)],
                  ([f(0.25), f(0.5)], None, {'Grad': [f(1.0), f(3.0), f(2.0), f(4.0)]}))]
        for name, code, words, want in cases:
            with self.subTest(case=name):
                got, calls = self.sample(code, (words + [0] * 4)[:8], '2d')
                self.assertEqual(calls[-1][1:], want)
                self.assertEqual(got, self.results(1 if want[1] == f(0.125) else 15))
        for name, code, words in (('tmml', word(0xdf58, 0, 4, *fields(3, (36, 13, 8))), xy), ('tmml.b', word(0xdf60, 0, 4, *fields(3)), xy + [HANDLE])):
            with self.subTest(case=name):
                got, calls = self.sample(code, (words + [0] * 4)[:8], '2d')
                self.assertEqual({tuple(c[1][0]) if isinstance(c[1][0], list) else tuple(c[1]) for c in calls}, {(f(0.25), f(0.5))})
                self.assertEqual(sorted(got[:2]), [int(v * 256) for v in (10.0, 20.0)])
        got, _ = self.sample(word(0xdf50, 0, 4, (22, 6, 1), (31, 4, 3)), [HANDLE] + [0] * 7, '2d')
        self.assertEqual(got[:2], list(TEXEL[:2]))

    def test_scalar_forms(self):
        # TLDS and TLD4S: up to four sources in two registers each, the results in Rd and Rd2 (28..35); the F16 forms pack two halves a register
        f = spirv.f2b
        g = [f(0.25), f(0.5)]
        tlds = {0: ('1d', [11], [], [11, 0], {'Lod': [0]}), 1: ('1d', [11], [2], [11, 0], {'Lod': [2]}), 2: ('2d', [11], [12], [11, 12], {'Lod': [0]}),
                4: ('2d', [11, 12], [0x3e2], [11, 12], {'Lod': [0], 'Offset': [2, MASK - 1]}), 5: ('2d', [11, 12], [2], [11, 12], {'Lod': [2]}),
                6: ('2dms', [11, 12], [5], [11, 12], {'Sample': [5]}), 7: ('3d', [11, 12], [13], [11, 12, 13], {'Lod': [0]}), 8: ('2darray', [6], [11, 12], [11, 12, 6], {'Lod': [0]}),
                12: ('2d', [11, 12], [2, 0x3e2], [11, 12], {'Lod': [2], 'Offset': [2, MASK - 1]})}
        cases = [(f'tlds {t}', 0xda00, 0xd200, ((53, 4, t),), kind, a, b, (coord, None, operands)) for t, (kind, a, b, coord, operands) in tlds.items()]
        cases += [('texs', 0xd800, 0xd000, ((53, 4, 1), (50, 3, 4)), '2d', g[:1], g[1:], (g, None, {})), ('texs level', 0xd800, 0xd000, ((53, 4, 3), (50, 3, 4)), '2d', g, [f(2.0)], (g, None, {'Lod': [f(2.0)]}))]
        cases += [('tld4s', 0xdf00, 0xdf80, ((52, 2, 2),), '2d', g[:1], g[1:], (g, 2, {})), ('tld4s offset', 0xdf00, 0xdf80, ((51, 1, 1), (52, 2, 1)), '2d', g, [0x3c05], (g, 1, {'Offset': [5, MASK - 3]})),
                  ('tld4s compare', 0xdf00, 0xdf80, ((50, 1, 1),), '2d', g, [f(0.125)], (g, f(0.125), {})),
                  ('tld4s compare offset', 0xdf00, 0xdf80, ((50, 1, 1), (51, 1, 1)), '2d', g, [0x3c05, f(0.125)], (g, f(0.125), {'Offset': [5, MASK - 3]}))]
        packed = [to_half(TEXEL[i]) | to_half(TEXEL[i + 1]) << 16 for i in (0, 2)]
        for name, op, op16, extra, kind, a, b, want in cases:
            for half_result in (False, True):
                with self.subTest(case=name, half=half_result):
                    mask = ((50, 3, 4),) if name.startswith('tlds') else ()   # RGBA with two destinations
                    code = word(op16 if half_result else op, 0, 4, (20, 8, 8), (28, 8, 2), (36, 13, 8), *mask, *extra)
                    got, calls = self.sample(code, (a + [0] * 4)[:4] + (b + [0] * 4)[:4], kind)
                    self.assertEqual(calls[-1][1:], want)
                    self.assertEqual(got, [packed[0], 0xaaaaaaaa, packed[1], 0xaaaaaaaa] if half_result else list(TEXEL))

    def test_kil(self):
        # The pixel is dropped only when the guard predicate and the condition hold
        flag = lambda p: word(0x3660, 0, 4, (3, 3, 0), (0, 3, PT), (20, 19, 0), (39, 3, PT), (49, 3, 5))   # P0 = R4 != 0 (ISETP.NE.U32)
        code = lambda condition: load_c3(1) + [flag(0), 0xe330 << 48 | condition, word(0x0100, 0, 0, (20, 32, 77), (12, 4, 15))]
        for guard, condition in ((0, 15), (0, 0), (8, 15)):
            for value in (0, 1):
                with self.subTest(guard=guard, condition=condition, value=value):
                    (mod, _), = translate([self.program(code(condition | guard << 16))], 'ps', fout={'0': 'uint'})[0]
                    env = Env(mod, c3([value]))
                    for _ in Lane(env, 0).run(): pass
                    self.assertEqual(bool(env.out), not (condition == 15 and value ^ guard >> 3))

    def test_fswzadd(self):
        # Two bits a lane of the quad, the first lane's lowest: a + b, a - b, b - a, b
        code = [load_c3() + [word(0x50f8, 0, 4, (20, 8, 5), (28, 8, 0b11100100))]]
        for lane, want in enumerate((5.0, 1.0, -1.0, 2.0)):
            (got,), _ = self.run_pixels(code, c3([spirv.f2b(3.0), spirv.f2b(2.0)]), lane=lane)
            self.assertEqual(spirv.b2f(got[0]), want, lane)


if __name__ == '__main__':
    unittest.main()
