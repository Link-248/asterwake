"""A value is computed where the program has it, even when it is only used after a write, a loop's next turn or a branch."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_rules as rules
import test_dmsh_control_flow as flow
import test_dmsh_maxwell_run as run

fixture, inst, MASK = run.fixture, rules.inst, rules.MASK
move = lambda d, s: inst(0x202, d, 0, [(32, 8, s), (72, 4, 15)])
mov = lambda d, value: inst(0x802, d, 0, [(32, 32, value), (72, 4, 15)])
lds = lambda d, offset: inst(0x984, d, 0xff, [(40, 24, offset), (73, 3, 4)])
sts = lambda offset, s: inst(0x388, 0, 0xff, [(40, 24, offset), (32, 8, s), (73, 3, 4)])
add = lambda d, a, b: inst(0x210, d, a, [(32, 8, b), (64, 8, 0xff), *rules.NO_CARRY, *rules.NO_PREDICATES])
above_zero = lambda p, a: inst(0x80c, 0, a, [(68, 3, 7), (73, 1, 1), (76, 3, 4), (81, 3, p), (84, 3, 7), (87, 3, 7)])


def jump(at, to, predicate):
    high, low = flow.bra(at, to, predicate)
    return struct.pack('<QQ', low, high)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class ReadOrder(unittest.TestCase):
    def test_two_words_of_shared_memory_swap(self):
        code = b''.join([mov(0, 0x111), mov(1, 0x222), sts(0, 0), sts(4, 1), lds(2, 0), lds(3, 4), sts(0, 3), sts(4, 2), rules.EXIT])
        [(mod, _)], _ = run.translate([code], 'cs', arch='sm86')
        self.assertEqual(run.execute(mod, {})[0], {0: 0x222, 1: 0x111})

    def test_sum_of_the_last_two_in_a_loop(self):
        start = [mov(0, 1), sts(0, 0), mov(1, 5), sts(4, 1), lds(0, 0), lds(1, 0), lds(2, 4), mov(4, MASK)]
        turn = [add(3, 0, 1), move(0, 1), move(1, 3), add(2, 2, 4), above_zero(0, 2)]   # next = a + b; a = b; b = next
        program = start + turn + [jump(len(start + turn), len(start), 0), sts(8, 0), rules.EXIT]
        [(mod, _)], _ = run.translate([b''.join(program)], 'cs', arch='sm86')
        self.assertEqual(run.execute(mod, {})[0][2], 8)   # 1 1 2 3 5 8

    def test_vote_before_a_branch(self):
        """The answer is about every invocation that reached the vote, not only about those that go on to use it."""
        vote = inst(0x806, 0xff, 0, [(72, 2, 1), (81, 3, 1), (87, 3, 0)])
        program = [lds(0, 0), above_zero(0, 0), vote, jump(3, 6, 0), rules.predicate(1, 1), sts(4, 1), rules.EXIT]
        [(_, asm)], _ = run.translate([b''.join(program)], 'cs', arch='sm86')
        body = asm[asm.index('OpFunction '):]
        self.assertLess(body.index('OpGroupNonUniform'), body.index('OpSelectionMerge'))


if __name__ == '__main__': unittest.main()
