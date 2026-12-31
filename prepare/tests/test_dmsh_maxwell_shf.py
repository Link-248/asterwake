"""Word-pair funnel shifts on SM50-family 64-bit instructions."""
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
INPUTS = [(x, n, y) for n in COUNTS for x, y in ((0x01234567, 0xfedcba98), (0x88888888, 0x55555555))]
# Fixed 64-bit instruction words with distinct sources and destination aliasing.
FIXED = (
    (0x36f806c000470e0e, 'left', 'u64', False, 4, 14, 14, 5, 13),
    (0x38f8016000170003, 'right', 's64', False, 1, 3, 0, 5, 2),
    (0x36fc020001070405, 'left', 'u32', True, 16, 5, 4, 5, 4),
    (0x5cf8444000d75255, 'right', 'u64', False, None, 85, 82, 13, 136),
    (0x5bf804c000a70808, 'left', 'u64', False, None, 8, 8, 10, 9),
    (0x5bf8010002f7ff2f, 'left', 'u32', False, None, 47, RZ, 47, 2),
)


def modes():
    # Signed and unsigned 32-bit types encode identically. Left always returns the high word.
    return itertools.product(('left', 'right', 'right_hi'), ('u32', 'u64', 's64'), (False, True))


def encode(direction, kind, wrap, imm=None, d=0, a=4, b=5, c=6, skip=False, *, sm=50):
    if direction not in ('left', 'right', 'right_hi'):
        raise ValueError('invalid SHF result')
    right = direction != 'left'
    if imm is None:
        opcode = 0x5cf8 if right else 0x5bf8
        count = sm50.field(b, 20, 8)
    else:
        opcode = 0x38f8 if right else 0x36f8
        count = sm50.field(imm, 20, 6)
    word = sm50.instruction(sm, opcode, d, a, c, invert=skip) | count
    word |= wrap << 50 | (direction == 'right_hi') << 48 | {'u32': 0, 'u64': 2, 's64': 3}[kind] << 37
    return word, direction, kind, wrap, imm, d, a, b, c, skip


def registers(a, b, c, imm):
    return a, b if imm is None else RZ, c


def pixel(word, direction, kind, wrap, imm, d, a, b, c, skip=False):
    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 1)
    regs = registers(a, b, c, imm)
    code = [fixture.maxwell_mov_c(r, 3, i) for i, r in enumerate(regs) if r != RZ and r not in regs[:i]]
    code.append(word)
    if d:
        code.append(0x5c98000000000000 | 15 << 39 | d << 20 | 7 << 16)
    return bytes(header) + fixture.maxwell_pack([*code, 0xe30000000007000f])


def expected(words, word, direction, kind, wrap, imm, d, a, b, c, skip=False):
    values = {RZ: 0}
    for reg, value in zip(registers(a, b, c, imm), words):
        values.setdefault(reg, value)
    if skip or d == RZ:
        return values[d]
    raw = values[b] if imm is None else imm
    width = 32 if kind == 'u32' else 64
    n = raw % width if wrap else min(raw, width)
    packed = struct.pack('<II', values[a], values[c])
    pair = int.from_bytes(packed, 'little', signed=kind == 's64')
    shifted = pair << n if direction == 'left' else pair >> n
    return (shifted if direction == 'right' else shifted >> 32) & video.MASK


def invalid():
    for direction, imm in itertools.product(('left', 'right'), (None, 3)):
        word, *args = encode(direction, 'u32', False, imm)
        for bits, reason in ((1 << 37, 'SHF width'), (1 << 49, 'SHF extended'), (3 << 48, 'SHF extended')):
            yield (word | bits, *args), reason
        if direction == 'left':
            yield (word | (1 << 48), *args), 'SHF left'


class Encoding(unittest.TestCase):
    def test_words(self):
        for word, *args in FIXED:
            for sm in sm50.MODELS:
                self.assertEqual(encode(*args, sm=sm)[0], word)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                encode('right', 's64', False, sm=sm)
        for n in (-1, 64):
            with self.assertRaises(ValueError):
                encode('left', 'u64', False, n)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Funnel(unittest.TestCase):
    def check(self, cases, inputs=INPUTS):
        video.Video.batch(self, [(case, None) for case in cases], pixel, expected, inputs, 'sm50')

    def test_register(self):
        self.check([encode(*mode) for mode in modes()])
        inputs = sm50.integer_vectors(3, seed=0x5bf8, shift=1, shift_bits=7)
        self.check([encode(*mode) for mode in modes()], inputs)

    def test_immediate(self):
        self.check([encode(*mode, n) for mode in modes() for n in (0, 1, 7, 31, 32, 33, 63)])

    def test_register_aliases(self):
        cases = list(FIXED)
        for mode in modes():
            for d, a, b, c in ((4, 4, 5, 6), (5, 4, 5, 6), (6, 4, 5, 6), (0, 4, 5, 4),
                               (0, 4, RZ, 6), (0, 4, 5, RZ), (0, RZ, 5, 6), (RZ, 4, 5, 6)):
                cases.append(encode(*mode, None, d, a, b, c))
            cases.append(encode(*mode, 31, d=4, skip=True))
        self.check(cases)

    def test_unsupported(self):
        video.Video.batch(self, list(invalid()), pixel, expected, INPUTS, 'sm50')


if __name__ == '__main__':
    unittest.main()
