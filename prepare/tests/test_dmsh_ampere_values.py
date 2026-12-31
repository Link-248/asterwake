"""Switch 2 arithmetic run on values: one instruction between loads of its sources from constants and a store of its result."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_division as division

run, fixture, op = division.run, division.fixture, division.Ampere.op
A, B, C, D = 4, 5, 6, 7   # registers: three sources from c3, the result
LOADS = [fixture.ampere_inst(0xa02, A + i, 0, ((38, 16, 4 * i), (54, 5, 3), (72, 4, 15))) for i in range(3)]


def results(cases):
    """[(raw instruction, [(a, b, c)])] → the result of each instruction for each of its triples"""
    out = []
    for (mod, _), (_, triples) in zip(run.translate([b''.join([*LOADS, op(raw, D, A, B, C), *division.Ampere.tail]) for raw, _ in cases], arch='sm86')[0], cases):
        out.append([run.execute(mod, run.c3(triple))[0][run.SINK] for triple in triples])
    return out


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class AmpereValues(unittest.TestCase):
    def test_half_products_with_a_zero_factor(self):
        # .DNZ (76): in each lane alone a zero factor makes the product zero, also with infinity or not-a-number; HFMA2 leaves its addend
        DNZ, inf_two, zero_three, one_five = 1 << 76, 0x7c004000, 0x00004200, 0x3c004500
        nan, six, eleven = 0x7e00, 0x4600, 0x4980
        got = results([(raw | dnz, [(inf_two, zero_three, one_five), (zero_three, inf_two, one_five)]) for raw in (0x7232, 0x7231) for dnz in (0, DNZ)])
        self.assertEqual(got, [[nan << 16 | six] * 2, [six] * 2, [nan << 16 | eleven] * 2, [0x3c00 << 16 | eleven] * 2])


if __name__ == '__main__': unittest.main()
