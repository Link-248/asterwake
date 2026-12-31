"""Observe values on both sides of a quad and on every lane of a 32-lane warp."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from dmsh_values import Program, Translated, Fragment, amp, bits, fp, program, run, shader
from test_dmsh_ampere_image_rules import mov32
from test_dmsh_maxwell_rules import RZ, i20, select, word
import test_dmsh_quad_swap as quad
from test_dmsh_ampere_atoms_cas import ldsm
from test_dmsh_ampere_warpsync import handoff, sync
from test_dmsh_sm50_vote import vote as vote50
from test_dmsh_ampere_vote import vote as vote86


class Exchange(Exception):
    """Stop at a quad instruction until all four of its operands are available."""


class QuadLane(Fragment):
    def exec(self, op, a):
        if op in ('OpDPdxFine', 'OpDPdyFine', 'OpGroupNonUniformQuadSwap', 'OpGroupNonUniformQuadBroadcast'):
            if self.cursor == len(self.answers):
                raise Exchange(op, *(self.v(i) for i in a[1:]))
            self.cursor += 1
            return self.answers[self.cursor - 1]
        return super().exec(op, a)


def pixels(mod, values, n=1):
    """Replay these side-effect-free fragments through the next quad operation.
    Read its actual operand in each invocation, including any preceding math.
    """
    answers = [[] for _ in values]
    for _ in range(16):
        pending, results = [], []
        for lane, x in enumerate(values):
            p = QuadLane(mod, {0: (bits(x), bits(99), bits(98), bits(97))}, lane=lane)
            p.cursor, p.answers = 0, answers[lane]
            try:
                results.append(p.result(n))
            except Exchange as e:
                pending.append(e.args)
        if not pending:
            return results
        if len(pending) != 4 or len({q[0] for q in pending}) != 1:
            raise AssertionError(pending)
        op = pending[0][0]
        for i, q in enumerate(pending):
            if op in ('OpDPdxFine', 'OpDPdyFine'):
                step = 1 if op == 'OpDPdxFine' else 2
                result = bits(fp(pending[i | step][1]) - fp(pending[i & ~step][1]))
            else:
                _, scope, _, selector = q
                if scope != 3:
                    raise AssertionError(q)
                src = i ^ (selector + 1) if op == 'OpGroupNonUniformQuadSwap' else selector
                result = pending[src][2]
            answers[i].append(result)
    raise AssertionError('too many quad operations')


def shuffle(sm86, form):
    # R4 is lane ID, R7 holds lane ID + 17. The result and predicate
    # each have their own array of 32 shared words for every operation.
    if sm86:
        code = [amp.inst(0x919, 4, 0), mov32(5, 3),
                amp.alu(0x10, 7, 4, 17, RZ, *amp.NO_CARRY, *amp.NO_PREDICATES, form=4)]
    else:
        code = [word(0xf0c8, 4, 0), word(0x0100, 5, 0, (20, 32, 3), (12, 4, 15)),
                word(0x3810, 7, 4, *i20(17)), word(0x3848, 9, 4, *i20(2))]
    for mode in (quad.IDX, quad.UP, quad.DOWN, quad.BFLY):
        mask = 0x1800 if mode == quad.UP else 0x1807
        if sm86:
            op = (0x389, 0x989, 0x589, 0xf89)[form]
            fields = [(53, 5, 3) if form & 1 else (32, 8, 5),
                      (40, 13, mask) if form & 2 else (64, 8, 6), (58, 2, mode), (81, 3, 0)]
            code += [mov32(6, mask), amp.inst(op, 0, 7, fields), amp.predicate(0, 1)]
            code += [amp.inst(0x388, 0, 4, [(78, 2, 1), (32, 8, d), (40, 24, (2 * mode + d) * 128),
                                            (73, 3, 4)]) for d in (0, 1)]
        else:
            code += [word(0x0100, 6, 0, (20, 32, mask), (12, 4, 15)),
                     word(0xef10, 0, 7, (20, 8, 3 if form & 1 else 5), (28, 2, form), (30, 2, mode),
                          (34, 13, mask) if form & 2 else (39, 8, 6)), *select(0, 1)]
            code += [word(0xef58, d, 9, (20, 24, (2 * mode + d) * 128), (48, 3, 4)) for d in (0, 1)]
    return program(sm86, code)


def votes(sm86, width, uniform, cases):
    # TID.X bit 0 alternates. Bit 5 is constant inside a guest warp and
    # distinguishes the two warps on a host subgroup with 64 invocations.
    code = ([amp.inst(0x919, 4, 0, [(72, 8, 33)])] if sm86 else
            [word(0xf0c8, 4, 0, (20, 8, 33)), word(0x3848, 9, 4, *i20(2))])
    for i, (bit, mode, inv) in enumerate(cases):
        if sm86:
            code += [amp.inst(0x804, 0, 4, [(32, 32, 1 << bit)]),
                     vote86(mode, bit, bit, inv, 0, uniform)]
            if uniform:
                code += [amp.inst(0x883, 1, 63, [(32, 32, 1 << bit)]),
                         amp.from_uniform(0, 0), amp.from_uniform(1, 1)]
            else:
                code.append(amp.inst(0x803, 1, RZ, [(32, 32, 1 << bit)]))
        else:
            code += [word(0x38f0, 0, 4, *i20(1 << bit)), vote50(mode, 0, bit, bit, inv),
                     word(0x38e8, 1, RZ, *i20(1 << bit))]
        for d in (0, 1):
            offset = 4 * width * (2 * i + d)
            code.append(amp.inst(0x388, 0, 4, [(78, 2, 1), (32, 8, d), (40, 24, offset), (73, 3, 4)])
                        if sm86 else word(0xef58, d, 9, (20, 24, offset), (48, 3, 4)))
    return program(sm86, code)


def matrix(width, count, transpose):
    # The first 32 lanes provide 32 row addresses. Give lanes 32..63 a
    # separate region so a read from the first warp is visible in the result.
    code = [amp.inst(0x919, 6, 0, [(72, 8, 33)]),
            amp.alu(0x24, 4, 6, 16, RZ, (81, 3, 7), (87, 3, 7), (90, 1, 1), form=4)]
    if transpose:
        code.append(amp.inst(0x882, 5, 0, [(32, 32, 64), (91, 1, 1)]))
    operation = ldsm(count, transpose, ur=5 if transpose else 0, offset=-64 if transpose else 0)
    code.append(operation.to_bytes(16, 'little'))
    for m in range(count):
        code.append(amp.inst(0x388, 0, 6, [(32, 8, 8 + m), (40, 24, 4 * width * (4 + m)),
                                          (73, 3, 4), (78, 2, 1)]))
    return program(True, code)


class WarpLane(run.Lane):
    def load(self, p, tid):
        if p.mem == 'in' and self.mod.builtin.get(p.key) == 'SubgroupId':
            return 0  # One host subgroup per workgroup.
        return super().load(p, tid)


def warp(mod, initial=(), result=None):
    env = run.Env(mod, {})
    if initial:
        variable, = (key for key, decl in mod.gvars.items() if decl[1] == 'Workgroup')
        for i, word in enumerate(initial):
            env.shared[variable, (i,)] = word
    width = mod.local_size
    lanes = [WarpLane(env, i).run() for i in range(width)]
    sends = [None] * width
    while True:
        requests = []
        for gen, reply in zip(lanes, sends):
            try:
                requests.append(gen.send(reply))
            except StopIteration:
                requests.append(None)
        if not any(requests):
            break
        if not all(requests) or any(q[:2] != requests[0][:2] for q in requests):
            raise AssertionError(requests)
        op = requests[0][0]
        if op == 'barrier':
            sends = [None] * width
        elif op == 'shuffle':
            # Poison an out-of-range read. A failed shuffle must select its own lane.
            sends = [requests[q[3]][2] if 0 <= q[3] < width else 0xdeadbeef for q in requests]
        elif op == 'ballot':
            mask = sum(1 << i for i, q in enumerate(requests) if q[2])
            sends = [(mask & 0xffffffff, mask >> 32, 0, 0)] * width
        elif op in ('all', 'any'):
            sends = [(all if op == 'all' else any)(q[2] for q in requests)] * width
        else:
            raise AssertionError(op)
    return {path[0]: v for (key, path), v in env.shared.items() if result is None or mod.names.get(key) == result}


QUAD_INPUTS = (3, 5, 11, -2)


def quads():
    for sm86, make in [(False, quad.maxwell), (True, quad.ampere)]:
        dx, dy = (0x66, 0x5a) if sm86 else (0x99, 0xa5)
        cases = [(1, quad.BFLY, dx, (2, 2, -13, -13)), (2, quad.BFLY, dy, (8, -7, 8, -7)),
                 (1, quad.BFLY, None, (5, 3, -2, 11)), (2, quad.BFLY, None, (11, -2, 3, 5)),
                 (3, quad.BFLY, None, (-2, 11, 5, 3))]
        cases += [(i, quad.IDX, None, (x,) * 4) for i, x in enumerate(QUAD_INPUTS)]
        if sm86:
            cases.append((RZ, quad.IDX, None, (3,) * 4))
        for lane, mode, add, want in cases:
            yield Program(sm86, make(lane, quad.QUAD, mode, add), lane, mode, add, want, stage='ps', subgroup_size=128)


def barriers():
    for op in (sync(), amp.inst(0xb1d, 0, 0), amp.inst(0x31d, 0, RZ, [(32, 8, RZ), (87, 3, 7)])):
        yield Program(True, handoff(op), op, local=[32, 1, 1], shared=256, subgroup_size=32)


def matrices():
    for width in (32, 64):
        for n in (1, 2, 4):
            for transpose in (False, True):
                yield Program(True, matrix(width, n, transpose), width, n, transpose,
                              local=[width, 1, 1], shared=32 * width, subgroup_size=width)


def ballots():
    for width in (32, 64):
        # On a 64-wide subgroup EQ also runs via a ballot for each half.
        cases = [(bit, mode, mode == 1) for bit in (0, 5) for mode in range(3 if width == 64 else 2)]
        for sm86 in (False, True):
            for u in ((False, True) if sm86 else (False,)):
                yield Program(sm86, votes(sm86, width, u, cases), width, u, cases,
                              local=[width, 1, 1], shared=8 * width * len(cases), subgroup_size=width)


def shuffles():
    for sm86 in (False, True):
        for form in range(4):
            yield Program(sm86, shuffle(sm86, form), form, local=[32, 1, 1], shared=1024, subgroup_size=32)


class Lanes(Translated):
    @shader(quads)
    def test_quad(self, mod, sm86, lane, mode, add, want):
        with self.subTest(sm86=sm86, lane=lane, mode=mode, add=add):
            self.assertEqual(pixels(mod, QUAD_INPUTS), [(bits(x),) for x in want])

    @shader(barriers)
    def test_handoff(self, mod, sm86, barrier):
        # Every invocation must see the last lane's write. Without the
        # rendezvous the first lane would read an uninitialized zero.
        with self.subTest(barrier=barrier.hex()):
            data = warp(mod)
            self.assertEqual([data[32 + i] for i in range(32)], [31] * 32)

    @shader(matrices)
    def test_matrix(self, mod, sm86, width, count, transpose):
        # NVIDIA PTX ldmatrix, cited by InstEmitAmpereTensor.cs. Number each
        # half by its position in memory, then transpose the array as a whole.
        initial = [(2*i + 1) | (2*i + 2) << 16 for i in range(4 * width)]
        data = warp(mod, initial)
        for base in range(0, width, 32):
            for m in range(count):
                first = 1 + 8 * base + 64 * m
                rows = [range(i, i+8) for i in range(first, first+64, 8)]
                elements = [x for row in (zip(*rows) if transpose else rows) for x in row]
                pairs = [a | b << 16 for a, b in zip(elements[::2], elements[1::2])]
                with self.subTest(width=width, count=count, transpose=transpose, warp=base, matrix=m):
                    start = width * (4 + m) + base
                    self.assertEqual([data[start + i] for i in range(32)], pairs)

    @shader(ballots)
    def test_votes(self, mod, sm86, width, uniform, cases):
        data = warp(mod)
        for i, (bit, mode, inv) in enumerate(cases):
            for lane in range(width):
                mask = 0xaaaaaaaa if bit == 0 else (0xffffffff if lane >= 32 else 0)
                if inv:
                    mask ^= 0xffffffff
                result = (mask == 0xffffffff, mask != 0, mask in (0, 0xffffffff))[mode]
                at = 2 * i * width + lane
                with self.subTest(sm86=sm86, uniform=uniform, width=width, lane=lane, case=cases[i]):
                    self.assertEqual((data[at], data[at + width]), (mask, int(result) << bit))

    @shader(shuffles)
    def test_warp(self, mod, sm86, form):
        data = warp(mod)
        for lane in range(32):
            group, index = divmod(lane, 8)
            for mode, target in enumerate((3, index - 3, index + 3, index ^ 3)):
                valid = 0 <= target < 8
                src = group * 8 + target if valid else lane
                with self.subTest(sm86=sm86, form=form, lane=lane, mode=mode):
                    at = 64 * mode + lane
                    self.assertEqual((data[at], data[at + 32]), (17 + src, int(valid)))


if __name__ == '__main__':
    unittest.main()
