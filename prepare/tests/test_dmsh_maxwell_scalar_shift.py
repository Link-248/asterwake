"""Scalar right and left shifts in the legacy 64-bit instruction family."""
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
import itertools
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import dmsh_sm50 as sm50
import test_dmsh_maxwell_video as video

fixture = video.fixture
RZ = sm50.RZ
COUNTS = (0, 1, 7, 30, 31, 32, 33, 63, 64, 65, 127, 0x80000000, 0xffffffff)
INPUTS = [(x, n) for n in COUNTS for x in (0x80000002, 0x55555555, 0x7ffffffe, 0xffffffff)]
# Fixed register, direct constant and immediate forms for both operations.
FIXED = (
    (0x5c48000000570405, 'left', False, 'reg', 5, False, 5, 4),
    (0x5c48008000a70808, 'left', True, 'reg', 10, False, 8, 8),
    (0x5c28000000370403, 'right', False, 'reg', 3, False, 3, 4),
    (0x5c29000000070b04, 'signed', False, 'reg', 0, False, 4, 11),
    (0x3848000000270704, 'left', False, 'imm', 2, False, 4, 7),
    (0x3828000000170305, 'right', False, 'imm', 1, False, 5, 3),
    (0x3829000001f70606, 'signed', False, 'imm', 31, False, 6, 6),
    (0x4c48000005c70a0a, 'left', False, 'cb', (0, 0x170), False, 10, 10),
    (0x4c28000007670b0b, 'right', False, 'cb', (0, 0x1d8), False, 11, 11),
    (0x4c29000005d70208, 'signed', False, 'cb', (0, 0x174), False, 8, 2),
)


def modes():
    for kind, wrap in itertools.product(('left', 'right', 'signed'), (False, True)):
        yield kind, wrap, False
        if kind != 'left':
            yield kind, wrap, True


def encode(kind, wrap, source, count, reverse=False, d=0, a=4, skip=False, *, sm=50):
    if kind not in ('left', 'right', 'signed') or (kind == 'left' and reverse):
        raise ValueError('invalid scalar shift mode')
    opcode = {'reg': 0x5c00, 'imm': 0x3800, 'cb': 0x4c00}[source]
    opcode |= {'left': 0x48, 'right': 0x28, 'signed': 0x29}[kind]
    if source == 'imm':
        if not -(1 << 19) <= count < (1 << 19):
            raise ValueError('immediate outside signed 20-bit range')
        operand = (count & 0x7ffff) << 20 | (count < 0) << 56
    else:
        if (source == 'cb') != isinstance(count, tuple) or (source == 'cb' and count[0] >= 18):
            raise ValueError('invalid direct shift source')
        operand = sm50.operand_b(count)
    word = sm50.instruction(sm, opcode, d, a, 0, invert=skip) | operand
    word |= reverse << 40 | wrap << 39
    return word, kind, wrap, source, count, reverse, d, a, skip


def pixel(word, kind, wrap, source, count, reverse, d, a, skip=False):
    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 1)
    code = [fixture.maxwell_mov_c(a, 3, 0)] if a != RZ else []
    if source == 'reg' and count not in (a, RZ):
        code.append(fixture.maxwell_mov_c(count, 3, 1))
    code.append(word)
    if d:
        code.append(0x5c98000000000000 | 15 << 39 | d << 20 | 7 << 16)
    return bytes(header) + fixture.maxwell_pack([*code, 0xe30000000007000f])


def constants(words, word, kind, wrap, source, count, reverse, d, a, skip=False):
    data = {('%fp_c3', 0): words[0]}
    if source == 'reg':
        data['%fp_c3', 4] = words[1]
    if source == 'cb':
        assert (f'%fp_c{count[0]}', count[1]) not in data
        data[f'%fp_c{count[0]}', count[1]] = words[1]
    return data


def expected(words, word, kind, wrap, source, count, reverse, d, a, skip=False):
    x = 0 if a == RZ else words[0]
    if d == RZ or skip:
        assert d in (a, RZ)
        return 0 if d == RZ else x
    if source == 'reg':
        raw = 0 if count == RZ else x if count == a else words[1]
    else:
        raw = count & video.MASK if source == 'imm' else words[1]
    n = raw % 32 if wrap else min(raw, 32)
    if reverse:
        x = sum(((x >> i) & 1) << (31 - i) for i in range(32))
    if kind == 'signed':
        x = int.from_bytes(x.to_bytes(4, 'little'), 'little', signed=True)
    return (x << n if kind == 'left' else x >> n) & video.MASK


class Encoding(unittest.TestCase):
    def test_words(self):
        for word, *args in FIXED:
            for sm in sm50.MODELS:
                self.assertEqual(encode(*args, sm=sm)[0], word)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                encode('left', False, 'reg', 4, sm=sm)
        for source, count in (('reg', 256), ('imm', -(1 << 19) - 1), ('imm', 1 << 19),
                              ('cb', (18, 0)), ('cb', (1, 2)), ('cb', (17, 65536))):
            with self.assertRaises(ValueError):
                encode('right', False, source, count)
        with self.assertRaises(ValueError):
            encode('left', False, 'reg', 4, True)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Scalar(unittest.TestCase):
    def check(self, cases, inputs=INPUTS):
        video.Video.batch(self, [(case, None) for case in cases], pixel, expected, inputs, 'sm50', constants)

    def test_register(self):
        cases = list(FIXED)
        for kind, wrap, reverse in modes():
            for d, a, b in ((0, 4, 5), (4, 4, 5), (5, 4, 5), (0, 4, 4), (0, RZ, 5),
                            (0, 4, RZ), (RZ, 4, 5)):
                cases.append(encode(kind, wrap, 'reg', b, reverse, d, a))
            cases.append(encode(kind, wrap, 'reg', 5, reverse, d=4, skip=True))
        self.check(cases)

    def test_immediate(self):
        cases = [encode(kind, wrap, 'imm', n, reverse) for kind, wrap, reverse in modes()
                 for n in (0, 1, 7, 31, 32, 33, 63, 64, 65, -1, -32, -33, -(1 << 19), (1 << 19) - 1)]
        self.check(cases, [(x, 0) for x in (0, 1, 0x80000000, 0x7fffffff, 0xfedcba98, 0x55555555)])

    def test_constant(self):
        self.check([encode(kind, wrap, 'cb', cb, reverse, d=d) for kind, wrap, reverse in modes()
                    for d, cb in ((0, (3, 4)), (0, (2, 4)), (4, (17, 0xfffc)), (0, (7, 0x8000)), (0, (12, 0)))])

    def test_mixed_inputs(self):
        cases = [encode(kind, wrap, source, count, reverse) for kind, wrap, reverse in modes()
                 for source, count in (('reg', 5), ('cb', (7, 16)))]
        self.check(cases, sm50.integer_vectors(2, seed=0x5c28, shift=1, shift_bits=6))


if __name__ == '__main__':
    unittest.main()
