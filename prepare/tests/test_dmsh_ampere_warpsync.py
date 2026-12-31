"""Execution ordering for a full, converged SM86 warp."""
from pathlib import Path
import re
import sys
import unittest

sys.path[:0] = [str(Path(__file__).resolve().parents[2] / 'prepare/tests'), str(Path(__file__).resolve().parents[2] / 'runtime/tests')]
import test_dmsh_ampere_imma as matrix
import test_dmsh_control_flow as flow
from test_dmsh_ampere_atoms_cas import EXIT
from test_dmsh_shared_spill import BAR, inst as pack

inst = matrix.ampere_inst
TID = inst(0x919, rd=4, ra=0, fields=((72, 8, 33),))
WRITE = inst(0x388, rd=0, ra=4, fields=((32, 8, 4), (73, 3, 4), (78, 2, 1)))
READ = inst(0x984, rd=8, ra=255, fields=((32, 6, 63), (40, 24, 124), (91, 1, 1), (73, 3, 4)))
SAVE = inst(0x388, rd=0, ra=4, fields=((32, 8, 8), (40, 24, 128), (73, 3, 4), (78, 2, 1)))


def sync(mask=0xffffffff, pred=7, *, sm=86):
    if sm != 86 or not 0 <= mask <= 0xffffffff or not 0 <= pred <= 15:
        raise ValueError((sm, mask, pred))
    return (matrix.AMPERE_CTL | 0x948 | pred << 12 | mask << 32 | 7 << 87).to_bytes(16, 'little')


def handoff(middle):
    # Lane i writes i. Every lane reads lane 31 and saves into a distinct second array.
    return TID + WRITE + middle + READ + SAVE + EXIT


def barriers(text):
    constants = dict(re.findall(r'%(\d+) = OpConstant %\d+ (\d+)', text))
    return [tuple(int(constants[arg]) for arg in args)
            for args in re.findall(r'OpControlBarrier %(\d+) %(\d+) %(\d+)', text)]


@unittest.skipUnless(matrix.XLATE and matrix.VAL and matrix.DIS, 'requires shader tools')
class WarpSync(unittest.TestCase):
    def test_order(self):
        self.assertEqual(int.from_bytes(sync(), 'little'), matrix.AMPERE_CTL | 0x03800000ffffffff00007948)
        self.assertEqual(int.from_bytes(sync(pred=0), 'little'), matrix.AMPERE_CTL | 0x03800000ffffffff00000948)
        for width in (16, 32, 64):
            asm = matrix.translate(handoff(sync()), 32, width)
            # Workgroup execution and memory scope. AcquireRelease, shared, storage and image.
            self.assertEqual(barriers(asm), [(2, 2, 0x948)])
            shared = re.search(r'%(\d+) = OpVariable %\d+ Workgroup', asm)[1]
            before, after = asm.split('OpControlBarrier')
            self.assertRegex(before, rf'%(\d+) = OpAccessChain %\d+ %{shared} %\d+\s+(?s:.*?)OpStore %\1 ')
            self.assertRegex(after, rf'%(\d+) = OpAccessChain %\d+ %{shared} %\d+\s+(?s:.*?)OpLoad %\d+ %\1\b')
            self.assertNotIn('OpMemoryBarrier', asm)

    def test_controls(self):
        for lanes, middle in [(32, b''), (32, sync(1)), (32, sync(pred=0)), (32, sync(pred=8)),
                              (32, sync(pred=15)), (64, sync()), (31, sync()),
                              (32, pack(*flow.bra(2, 4, pred=0)) + sync()),
                              (32, pack(*flow.bra(2, 3)) + sync())]:
            self.assertEqual(barriers(matrix.translate(handoff(middle), lanes, 32)), [])
        self.assertEqual(barriers(matrix.translate(handoff(pack(*BAR)), 32, 32)), [(2, 2, 0x108)])
        self.assertEqual(barriers(matrix.translate(handoff(sync() * 2), 32, 32)), [(2, 2, 0x948)] * 2)
        for sm in (53, 75, 80, 90):
            with self.assertRaises(ValueError):
                sync(sm=sm)
