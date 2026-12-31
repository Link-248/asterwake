# MIT License
#
# Copyright © 2022 Collabora, Ltd.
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

"""SM86 binary matrix multiplication on one or two complete warps."""
from itertools import product
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_imma as matrix

SHAPE = (8, 128, 1)
REGS = (12, 4, 8, 12)
RECORDS = (
    ((0x000000000001041e, 0x0000001e0b0a723d), (10, 11, 30, 30), False),
    ((0x040000000001040e, 0x000000191e18723d), (24, 30, 25, 14), False),
    ((0x000000000001041e, 0x000000051e04723d), (4, 30, 5, 30), False),
    ((0x0000000000010414, 0x0000001e0e16723d), (22, 14, 30, 20), False),
    ((0x0000000000010406, 0x0000001e0302723d), (2, 3, 30, 6), False),
    ((0x000000000001040a, 0x0000001e120a723d), (10, 18, 30, 10), False),
    ((0x000000000001441e, 0x0000001e0b0a723d), (10, 11, 30, 30), True),
)


def bmma(regs, use_and, *, sm=86):
    if sm != 86 or any(not 0 <= r <= 255 for r in regs):
        raise ValueError((sm, regs))
    d, a, b, c = regs
    return (matrix.AMPERE_CTL | 0x723d | d << 16 | a << 24 | b << 32 | c << 64 |
            1 << 74 | use_and << 78 | 1 << 80)


def vectors(regs, lanes):
    yield next(matrix.inputs(SHAPE, regs, lanes, seed=294))
    if regs == REGS:
        for x, y in ((0, 0), (0, matrix.MASK), (matrix.MASK, matrix.MASK), (0x55555555, 0xaaaaaaaa)):
            yield [x]*lanes + [y]*lanes + [0x7fffffff, 0x80000000, 0xffffffff, 0]*(lanes//2)
        for i in (0, 1, 3):
            yield [((1 << (lane % 32)) if lane % 4 == i else 0) for lane in range(lanes)] + [
                (1 << (lane % 32)) for lane in range(lanes)] + [0]*(2*lanes)


def expected(regs, use_and, lanes, data):
    """Reconstruct 128-bit rows and columns before evaluating the full 8x8 output."""
    _, a, b, c = regs
    reads, _ = matrix.layout(SHAPE, regs)
    bank = {r: data[i*lanes:(i+1)*lanes] for i, r in enumerate(reads)}
    bank[255] = bank[256] = [0]*lanes
    result = [None]*(2*lanes)
    for warp in range(0, lanes, 32):
        def packets(reg):
            words = bank[reg][warp:warp+32]
            return [sum(v << (32*i) for i, v in enumerate(words[j:j+4])) for j in range(0, 32, 4)]
        rows, cols = packets(a), packets(b)
        for row, col in product(range(8), repeat=2):
            bits = rows[row] & cols[col] if use_and else rows[row] ^ cols[col]
            lane = warp + row*4 + col//2
            word = col % 2
            result[word*lanes+lane] = (bank[c+word][lane] + bits.bit_count()) & matrix.MASK
    return result


def translate(word, regs=REGS, lanes=64, subgroup=64):
    return matrix.translate(matrix.compute(SHAPE, regs, word, lanes), lanes, subgroup)


@unittest.skipUnless(matrix.XLATE and matrix.VAL and matrix.DIS, 'requires shader tools')
class BinaryMatrix(unittest.TestCase):
    def check(self, asm, regs, use_and, lanes, subgroup):
        self.assertNotIn('OpTypeInt 64', asm)
        for data in vectors(regs, lanes):
            self.assertEqual(matrix.evaluate(asm, lanes, subgroup, data),
                             expected(regs, use_and, lanes, data))

    def test_records(self):
        for (hi, lo), regs, use_and in RECORDS:
            word = matrix.AMPERE_CTL | hi << 64 | lo
            self.assertEqual(bmma(regs, use_and), word & ~(1 << 122))
            asm = translate(word, regs)
            self.assertEqual(asm.count('OpGroupNonUniformShuffle '), 12)
            self.assertEqual(asm.count('OpBitCount '), 8)
            self.check(asm, regs, use_and, 64, 64)

    def test_warps(self):
        for use_and, lanes, subgroup in product((False, True), (32, 64), (32, 64)):
            asm = translate(bmma(REGS, use_and), REGS, lanes, subgroup)
            self.check(asm, REGS, use_and, lanes, subgroup)
            if lanes == subgroup == 64:
                broken = asm.replace(' -32\n', ' 0\n')
                self.assertNotEqual(broken, asm)
                with self.assertRaises(AssertionError):
                    matrix.evaluate(broken, lanes, subgroup, next(vectors(REGS, lanes)))

    def test_alias(self):
        for regs in ((4, 4, 8, 12), (8, 4, 8, 12), (4, 5, 4, 4), (4, 4, 4, 4), (4, 4, 8, 255),
                     (0, 255, 8, 12), (0, 4, 255, 12), (252, 254, 253, 252)):
            for use_and in (False, True):
                asm = translate(bmma(regs, use_and), regs)
                self.check(asm, regs, use_and, 64, 64)

    def test_invalid(self):
        for sm in (70, 75, 80, 90):
            with self.assertRaises(ValueError):
                bmma(REGS, False, sm=sm)
        word = bmma(REGS, False)
        for bit in (12, 40, 63, 72, 73, 74, 75, 76, 77, 79, 80, 81, 82, 83, 84, 85, 86, 87, 91, 104):
            with self.subTest(bit=bit), self.assertRaisesRegex(AssertionError, 'BMMA shape or controls'):
                translate(word ^ (1 << bit))
        for other in (0x0000000000010c040000003a3a24723d, 0x000000000001141c000000021010723d):
            with self.assertRaisesRegex(AssertionError, 'BMMA shape or controls'):
                translate(other | matrix.AMPERE_CTL)
        self.assertNotIn('OpGroupNonUniformShuffle ', translate(word ^ (1 << 15)))
        for d, c in ((1, 12), (254, 12), (255, 12), (0, 13), (0, 254)):
            with self.assertRaisesRegex(AssertionError, 'BMMA register group'):
                translate(bmma((d, 4, 8, c), False))
        for lanes, subgroup in ((16, 32), (48, 64), (32, 16)):
            with self.assertRaisesRegex(AssertionError, 'complete compute warps'):
                translate(word, REGS, lanes, subgroup)
        pixel = matrix.pixel_header() + word.to_bytes(16, 'little') + matrix.ampere_inst(0x94d, fields=((87, 3, 7),))
        with self.assertRaisesRegex(AssertionError, 'complete compute warps'):
            matrix.interp.IndexedFragmentInterpolation.translate(self, pixel, 'sm86')


if __name__ == '__main__':
    unittest.main()
