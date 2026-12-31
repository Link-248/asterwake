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

"""SM86 compute shaders whose only workgroup operation is compare-exchange or matrix load."""
from itertools import product
import unittest
from ampere_uniform import input_rows
from test_dmsh_ampere_atoms import AMPERE_CTL, STRIDE, ampere_inst, matrix, program

EXIT = ampere_inst(0x94d, fields=((87, 3, 7),))


def cas(*, rd=8, ra=4, rb=5, rc=6, offset=0, stride=1, mode=0, guard=7, sm=86):
    """Separate expected and replacement operands, no uniform base."""
    if sm != 86 or mode not in (0, 1, 3) or not -(1 << 23) <= offset < 1 << 23:
        raise ValueError((sm, mode, offset))
    fields = ((guard, 12, 4), (rd, 16, 8), (ra, 24, 8), (rb, 32, 8),
              (offset & 0xffffff, 40, 24), (rc, 64, 8), (STRIDE.index(stride), 78, 2),
              (mode, 87, 2))
    word = AMPERE_CTL | 0x38d
    for v, pos, size in fields:
        if not 0 <= v < 1 << size:
            raise ValueError((pos, v))
        word |= v << pos
    return word


def ldsm(count, transpose, *, rd=8, ra=4, ur=0, offset=0, sm=86):
    if (sm != 86 or transpose not in (0, 1) or not -(1 << 23) <= offset < 1 << 23 or
            not 0 <= ur < 64 or not 0 <= rd < 256 or not 0 <= ra < 256):
        raise ValueError((sm, transpose, offset, rd, ra, ur))
    return (AMPERE_CTL | 0x783b | rd << 16 | ra << 24 | ur << 32 |
            (offset & 0xffffff) << 40 | (1, 2, 4).index(count) << 72 |
            transpose << 78 | bool(ur) << 91)


def mov(reg, offset):
    return ampere_inst(0xa02, rd=reg, fields=((38, 16, offset), (54, 5, 3), (72, 4, 15)))


def store(reg, offset, *, shared=False):
    return ampere_inst(0x388 if shared else 0x387, rd=0, ra=255,
                       fields=((32, 8, reg), (40, 24, offset), (73, 3, 4)))


def isolated(word, count=1):
    # Use private local stores to keep the result live without introducing LDS or STS.
    dest = word >> 16 & 255
    ops = [mov(4+i, 4*i) for i in range(3)]
    if word & (1 << 91) and word & 0xfff == 0x83b:
        ops.append(ampere_inst(0xab9, rd=word >> 32 & 63,
                               fields=((38, 16, 12), (54, 5, 3), (73, 3, 4))))
    ops.append(word.to_bytes(16, 'little'))
    ops.extend(store(dest+i, 4*i) for i in range(count))
    return b''.join([*ops, EXIT])


def initialized(word):
    # c3 = index, expected, replacement, old. No undefined workgroup inputs.
    rd = word >> 16 & 255
    ops = [mov(4+i, 4*i) for i in range(4)]
    if word >> 12 & 7 == 0:
        ops.append(ampere_inst(0x20c, ra=5, fields=(
            (32, 8, 255), (68, 3, 7), (76, 3, 2), (81, 3, 0),
            (84, 3, 7), (87, 3, 7))))
    return b''.join([*ops, store(7, 128, shared=True), word.to_bytes(16, 'little'),
                     store(rd, 512, shared=True),
                     ampere_inst(0x984, rd=9, ra=255, fields=((32, 6, 63), (91, 1, 1),
                                                             (40, 24, 128), (73, 3, 4))),
                     store(9, 516, shared=True), EXIT])


class SharedDiscovery(unittest.TestCase):
    def test_cas_only(self):
        hi, lo = (0x000fea0000000037, 0x000000363707738d)
        self.assertEqual(cas(rd=7, ra=55, rb=54, rc=55), hi << 64 | lo)
        asm = matrix.translate(isolated(cas()), 1, 32)
        self.assertRegex(asm, r'OpVariable %\d+ Workgroup')
        self.assertEqual(asm.count('OpAtomicCompareExchange'), 1)
        self.assertNotIn('OpAtomicIAdd', asm)

    def test_matrix_only(self):
        hi, lo = (0x000fea0000000200, 0x000000000244783b)
        self.assertEqual(ldsm(4, False, rd=68, ra=2), hi << 64 | lo)
        asm = matrix.translate(isolated(ldsm(4, False), 4), 32, 32)
        self.assertRegex(asm, r'OpVariable %\d+ Workgroup')
        self.assertIn('OpGroupNonUniformShuffle', asm)
        self.assertEqual(asm.count('OpControlBarrier'), 2)

    def test_matrix_variants(self):
        for n, trans, ur, subgroup in product((1, 2, 4), (False, True), (0, 5), (32, 64)):
            with self.subTest(n=n, trans=trans, ur=ur, subgroup=subgroup):
                word = ldsm(n, trans, ur=ur, offset=-64 if trans else 16)
                asm = matrix.translate(isolated(word, n), 32, subgroup)
                self.assertRegex(asm, r'OpVariable %\d+ Workgroup')
                self.assertEqual(asm.count('OpGroupNonUniformShuffle'), n*(2 if trans else 1))
                self.assertEqual(asm.count('OpControlBarrier'), 2)
        local = matrix.translate(mov(4, 0)+store(4, 0)+EXIT, 32, 32)
        self.assertNotRegex(local, r'OpVariable %\d+ Workgroup')

    def test_effect(self):
        cases = [(old, replace) for old in (0, 1, 0x80000000, 0xffffffff)
                 for replace in (1, 0, 0xffffffff)]
        cases.extend(input_rows(2))
        for mode in (0, 1, 3):
            execute = program(matrix.translate(initialized(cas(mode=mode)), 1, 32))
            for (old, replace), match in product(cases, (False, True)):
                compare = old if match else old ^ 0x80000000
                result = old if not mode else int(match)
                want = [result, replace if match else old]
                self.assertEqual(execute([128, compare, replace, old]), (want, ['CompareExchange']))

    def test_address_and_aliases(self):
        for stride, offset in product(STRIDE, (-0x800000, -16, 0, 0x7ffff0)):
            index = ((128-offset)//stride) & 0xffffffff
            execute = program(matrix.translate(initialized(cas(stride=stride, offset=offset)), 1, 32))
            self.assertEqual(execute([index, 7, 9, 7]), ([7, 9], ['CompareExchange']))
        for spec in [dict(rd=d) for d in (4, 5, 6, 255)] + [
                dict(ra=255, offset=128), dict(rb=255), dict(rc=255), dict(rc=5)]:
            execute = program(matrix.translate(initialized(cas(**spec)), 1, 32))
            compare = 0 if spec.get('rb') == 255 else 42
            replace = {255: 0, 5: 42}.get(spec.get('rc'), 93)
            result = 0 if spec.get('rd') == 255 else compare
            self.assertEqual(execute([128, 42, 93, compare]), ([result, replace], ['CompareExchange']))

    def test_guard(self):
        for guard in (0, 8):
            execute = program(matrix.translate(initialized(cas(guard=guard, rd=6)), 1, 32))
            for compare in (0, 1, 0x80000000):
                enabled = bool(guard) == bool(compare)
                want = ([compare, 99], ['CompareExchange']) if enabled else ([99, compare], [])
                self.assertEqual(execute([128, compare, 99, compare]), want)

    def test_invalid(self):
        for sm in (50, 70, 75, 80, 89, 90, 100):
            with self.assertRaises(ValueError):
                cas(sm=sm)
            with self.assertRaises(ValueError):
                ldsm(1, False, sm=sm)
        for invalid in (dict(mode=2), dict(stride=2), dict(rb=256), dict(offset=1 << 23)):
            with self.assertRaises(ValueError):
                cas(**invalid)
        # A recorded wide instruction must never silently perform the low-word exchange.
        invalid = [0x000fea000180040a000000080d06738d]
        invalid.extend(cas() | (1 << n) for n in (*range(72, 78), *range(80, 87), *range(88, 105)))
        for word in invalid:
            with self.subTest(word=hex(word)), self.assertRaisesRegex(AssertionError, 'ATOMS.CAS word form'):
                matrix.translate(isolated(word), 1, 32)
        for bits in (3 << 72, 2 << 78, 3 << 78):
            with self.assertRaisesRegex(AssertionError, 'LDSM mode'):
                matrix.translate(isolated(ldsm(1, False) | bits), 32, 32)


if __name__ == '__main__':
    unittest.main()
