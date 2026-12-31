"""Whole-number division as the consoles' shader compiler writes it, from a reciprocal: exact for every number, on a graphics chip whose division is a few units off in the last place."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_maxwell_run as run
from test_dmsh_maxwell_rules import MASK, word

fixture = run.fixture
RZ, N, D, C, Q, T = 255, 4, 5, 6, 7, 8   # registers: n and d (from c3), the reciprocal, the quotient, a scratch register


class Maxwell:
    arch = 'sm50'
    head, tail = run.load_c3(2), [run.sts(Q, run.SINK), run.EXIT]
    join = staticmethod(lambda code: code)
    i2f = staticmethod(lambda d, b, zero: word(0x5cb8, d, 0, (8, 4, 10), (20, 8, b), (39, 2, 3 * zero)))
    rcp = staticmethod(lambda d, b: word(0x5080, d, b, (20, 4, 4)))
    add = staticmethod(lambda d, a, value: word(0x1c00, d, a) | (value & MASK) << 20)
    fmul = staticmethod(lambda d, a, b: word(0x5c68, d, a, (20, 8, b), (39, 2, 3), (44, 1, 1)))
    f2i = staticmethod(lambda d, b: word(0x5cb0, d, 10, (20, 8, b), (39, 2, 3), (44, 1, 1)))
    rest = staticmethod(lambda d, q: [word(0x5c38, d, q, (20, 8, D)), word(0x5c11, d, N, (20, 8, d))])   # n - q * d
    plus = staticmethod(lambda d, a, b: word(0x5c10, d, a, (20, 8, b)))
    correct = staticmethod(lambda q, r: [word(0x5b5c, r, r, (20, 8, D), (39, 3, 7)), word(0x5c11, q, q, (20, 8, r))])   # ISET.GE.U32, then minus -1


class Ampere:
    arch = 'sm86'
    join = b''.join
    op = staticmethod(lambda raw, d=0, a=0, b=0, c=0: (fixture.AMPERE_CTL | raw | d << 16 | a << 24 | b << 32 | c << 64).to_bytes(16, 'little'))
    head = [fixture.ampere_inst(0xa02, N + i, 0, ((38, 16, 4 * i), (54, 5, 3), (72, 4, 15))) for i in (0, 1)]
    tail = [fixture.ampere_inst(0x388, 0, RZ, ((32, 8, Q), (40, 24, 4 * run.SINK), (73, 3, 4))), fixture.ampere_inst(0x94d, fields=((87, 3, 7),))]
    i2f = classmethod(lambda x, d, b, zero: x.op(0x20d0000000000000007245 if zero else 0x2010000000000000007245, d, 0, b))
    rcp = classmethod(lambda x, d, b: x.op(0x10000000000000007308, d, 0, b))
    add = classmethod(lambda x, d, a, value: x.op(0x7ffe0ff0000000000007810, d, a, value & MASK))
    fmul = classmethod(lambda x, d, a, b: x.op(0x41c0000000000000007220, d, a, b))
    f2i = classmethod(lambda x, d, b: x.op(0x21f0000000000000007305, d, 0, b))
    rest = classmethod(lambda x, d, q: [x.op(0x78e0a000000000000007224, d, RZ, RZ, q), x.op(0x78e02000000000000007224, d, d, D, N)])
    plus = classmethod(lambda x, d, a, b: x.op(0x7ffe0ff0000000000007210, d, a, b))
    correct = classmethod(lambda x, q, r: [x.op(0x3f06070000000000000720c, 0, r, D), x.op(0x7ffe0ff0000000100000810, q, q)])   # P0 = r >= d (unsigned); @P0 q += 1


def division(x):
    step = lambda d, n: [x.i2f(d, n, True), x.fmul(d, C, d), x.f2i(d, d)]
    return x.join([*x.head, x.i2f(C, D, False), x.rcp(C, C), x.add(C, C, -2), *step(Q, N), *x.rest(T, Q), *step(T, T), x.plus(Q, Q, T), *x.rest(T, Q), *x.correct(Q, T), *x.tail])


def quotient(mod, n, d, ulps=0):
    """The program's result where 1 / x comes out so many units in the last place away"""
    class Lane(run.Lane):
        def exec(self, op, a):
            v = super().exec(op, a)
            return v + ulps if op == 'OpFDiv' else v
    env = run.Env(mod, run.c3([n, d]))
    for _ in Lane(env, 0).run(): pass
    return next(v for (_, path), v in env.shared.items() if path[0] == run.SINK)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Division(unittest.TestCase):
    def test_exact_with_an_inexact_reciprocal(self):
        divisors = (1, 2, 3, 7, 10, 255, 641, 4097, 65535, 65537, 0xffffff, 0x1000001, 0x7fffffff, 0x80000001, MASK)
        pairs = {(n & MASK, d) for d in divisors for top in (100, 1 << 24, 0x3ffffff, 1 << 31, MASK) for k in [max(top // d, 1) * d] for n in (k - 1, k, k + 1)} | {(0, 1), (0, 9), (5, MASK), (MASK, 1)}
        for x in (Maxwell, Ampere):
            [(mod, _)], _ = run.translate([division(x)], arch=x.arch)
            wrong = [(n, d, ulps) for n, d in sorted(pairs) for ulps in range(-3, 4) if quotient(mod, n, d, ulps) != n // d]
            with self.subTest(arch=x.arch): self.assertEqual(wrong, [])

    def test_only_the_estimate_of_a_division_changes(self):
        # -2 added to a number that is no reciprocal, and another number added to a reciprocal
        for x in (Maxwell, Ampere):
            plain = x.join([*x.head, x.add(Q, N, -2), *x.tail])
            other = x.join([*x.head, x.i2f(C, D, False), x.rcp(C, C), x.add(Q, C, -3), *x.tail])
            [(plain, _), (other, _)], _ = run.translate([plain, other], arch=x.arch)
            with self.subTest(arch=x.arch):
                self.assertEqual(quotient(plain, 50, 1), 48)
                self.assertEqual(quotient(other, 0, 4), 0x3e800000 - 3)


if __name__ == '__main__': unittest.main()
