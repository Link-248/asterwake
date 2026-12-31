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

"""SM86 VOTE reads one lane predicate for both destinations."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_imma as matrix

inst = matrix.ampere_inst


def vote(mode, src=0, pd=0, inv=False, rd=0, uniform=False, *, sm=86):
    if (sm != 86 or mode not in range(3) or src not in range(8) or pd not in range(8)
            or rd not in range(64 if uniform else 256)):
        raise ValueError((sm, mode, src, pd, rd))
    return inst(0x886 if uniform else 0x806, rd, 0, (
        (72, 2, mode), (81, 3, pd), (87, 3, src), (90, 1, inv)))


def kernel(mode, src=0, pd=0, inv=False, rd=0, uniform=False, *, lanes=32, scale=1):
    # Select the low lane bit into any source Px. Observe both outputs separately.
    ops = [inst(0x919, 6, 0, ((72, 8, 33),)), inst(0x919, 4, 0, ((72, 8, 0),)),
           inst(0x824, 4, 4, ((32, 32, scale << src), (64, 8, 255), (81, 3, 7))),
           inst(0x804, 0, 4, ((32, 32, 1 << src),)),
           vote(mode, src, pd, inv, rd, uniform)]
    if uniform:
        ops.append(inst(0x883, 1, 63, ((32, 32, 1 << pd),)))
        for r in (rd, 1):
            ops.append(inst(0xc02, r, 0, ((32, 6, r), (72, 4, 15), (91, 1, 1))))
    else:
        ops.append(inst(0x803, 1, 255, ((32, 32, 1 << pd),)))
    for i, r in enumerate((rd, 1)):
        ops.append(inst(0x388, 0, 6, ((32, 8, r), (40, 24, 4*lanes*i), (73, 3, 4), (78, 2, 1))))
    return b''.join(ops) + inst(0x94d, fields=((87, 3, 7),))


def inputs(asm):
    """Follow single-block function temporaries to each subgroup operation’s input."""
    expr = {}
    memory = {}
    for text in asm.splitlines():
        line = text.split()
        if not line:
            continue
        if line[0] == 'OpStore':
            memory[line[1]] = expr.get(line[2], line[2])
        elif len(line) > 3 and line[1] == '=':
            dst, _, op, _, *args = line
            expr[dst] = memory.get(args[0], dst) if op == 'OpLoad' else dst
            if op.startswith('OpGroupNonUniform'):
                yield op, expr[args[-1]]


@unittest.skipUnless(matrix.XLATE and matrix.VAL and matrix.DIS, 'requires shader tools')
class Vote(unittest.TestCase):
    def test_alias(self):
        for mode, name in enumerate(('All', 'Any', 'AllEqual')):
            with self.subTest(mode=mode):
                asm = matrix.translate(kernel(mode), 32, 32)
                sources = dict(inputs(asm))
                self.assertEqual(sources['OpGroupNonUniformBallot'], sources['OpGroupNonUniform' + name])

    def test_split(self):
        for width, mode in ((64, 1), (128, 1)):
            with self.subTest(width=width):
                asm = matrix.translate(kernel(mode, 6, 6, lanes=width), width, width)
                masks = [src for op, src in inputs(asm) if op == 'OpGroupNonUniformBallot']
                self.assertGreaterEqual(len(masks), width // 32)
                self.assertEqual(len(set(masks)), 1)

    def test_controls(self):
        for shader in (kernel(0, 3, 3, True), kernel(0, 3, 4), kernel(0, 3, 3, uniform=True)):
            sources = dict(inputs(matrix.translate(shader, 32, 32)))
            self.assertEqual(sources['OpGroupNonUniformBallot'], sources['OpGroupNonUniformAll'])
        ops = dict(inputs(matrix.translate(kernel(1, rd=255), 32, 32)))
        self.assertEqual(list(ops), ['OpGroupNonUniformAny'])

    def test_fields(self):
        self.assertEqual(int.from_bytes(vote(1, 3, 7, True, 32), 'little'),
                         matrix.AMPERE_CTL | 0x058e01000000000000207806)
        with self.assertRaises(ValueError):
            vote(3)
        with self.assertRaises(ValueError):
            vote(1, sm=70)
