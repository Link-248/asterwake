"""Bitfield ranges and operand forms for the 64-bit instruction family."""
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
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import dmsh_sm50 as sm50
import test_dmsh_maxwell_video as video

fixture = video.fixture
RZ = sm50.RZ
MODES = (('u', False), ('u', True), ('s', False), ('s', True), ('insert', False))
RANGES = (0, 1, 32, 255, 0x100, 0x11f, 0x120, 0x1ff, 0x21f, 0x817, 0x818,
          0x819, 0x1f01, 0x2000, 0x2001, 0x2100, 0xff00, 0xffff, 0x50008)
DATA = ((0x80020043, 0x76543210), (0x7ffefffe, 0x89abcdef), (0x89abcde, 0))
INPUTS = [(x, r, base) for r in RANGES for x, base in DATA]
FIXED = (
    (0x3800000081770203, 'u', False, 'I', 0x817, None, 3, 2),
    (0x380100010007081a, 's', False, 'I', 0x1000, None, 26, 8),
    (0x3800010200072222, 'u', True, 'I', 0x2000, None, 34, 34),
    (0x36f00201f0170604, 'insert', False, 'I', 0x1f01, 4, 4, 6),
    (0x5c00000002170b0c, 'u', False, 'R', 33, None, 12, 11),
    (0x5c01000001470509, 's', False, 'R', 20, None, 9, 5),
    (0x53f0140005d72727, 'insert', False, 'Rc', 40, (0, 0x174), 39, 39),
)


def encode(mode, reverse, form, b, c=None, d=0, a=4, skip=False, *, sm=50):
    if (mode, reverse) not in MODES or (mode == 'insert') != (c is not None):
        raise ValueError('invalid bitfield mode or base')
    if mode == 'insert':
        opcode = {'R': 0x5bf0, 'I': 0x36f0, 'C': 0x4bf0, 'Rc': 0x53f0}[form]
    else:
        opcode = {'R': 0x5c00, 'I': 0x3800, 'C': 0x4c00}[form]
    # In Rc the 8-bit register field encodes the range, the buffer encodes the base.
    value, reg = (c, b) if form == 'Rc' else (b, c)
    if form == 'I':
        if not -(1 << 19) <= b < (1 << 19):
            raise ValueError('immediate outside signed 20-bit range')
        operand = (b & 0x7ffff) << 20 | (b < 0) << 56
    else:
        direct = form in ('C', 'Rc')
        if direct != isinstance(value, tuple) or (direct and value[0] >= 18):
            raise ValueError('invalid direct bitfield source')
        operand = sm50.operand_b(value)
    word = sm50.instruction(sm, opcode, d, a, reg if reg is not None else 0, invert=skip)
    word |= operand | (mode == 's') << 48 | reverse << 40
    return word, mode, reverse, form, b, c, d, a, skip


def pixel(word, mode, reverse, form, b, c, d, a, skip=False, literal=None):
    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 1)
    code = []
    loaded = {RZ}
    for i, reg in enumerate((a, b if form in ('R', 'Rc') else None, c if form != 'Rc' else None)):
        if reg is not None and reg not in loaded:
            if i == 0 and literal is not None:
                code.append(0x010000000007f000 | literal << 20 | reg)
            else:
                code.append(fixture.maxwell_mov_c(reg, 3, i))
            loaded.add(reg)
    code.append(word)
    if d:
        code.append(0x5c98000000000000 | 15 << 39 | d << 20 | 7 << 16)
    return bytes(header) + fixture.maxwell_pack([*code, 0xe30000000007000f])


def constants(words, word, mode, reverse, form, b, c, *args):
    data = {('%fp_c3', 4*i): x for i, x in enumerate(words)}
    if form in ('C', 'Rc'):
        bank, offset = b if form == 'C' else c
        data[f'%fp_c{bank}', offset] = words[1 if form == 'C' else 2]
    return data


def expected(words, word, mode, reverse, form, b, c, d, a, skip=False, literal=None):
    x = 0 if a == RZ else words[0] if literal is None else literal
    if d == RZ or skip:
        assert d in (a, RZ)
        return 0 if d == RZ else x
    regs = {RZ: 0, a: x}
    if form in ('R', 'Rc'):
        raw = regs.setdefault(b, words[1])
    else:
        raw = b if form == 'I' else words[1]
    start, size = raw & 255, (raw >> 8) & 255
    if mode == 'insert':
        base = words[2] if form == 'Rc' else regs.get(c, words[2])
        return sum(((x >> (i-start) if start <= i < start+size else base >> i) & 1) << i
                   for i in range(32))

    # Read from a conceptually unbounded sequence padded with the field's sign.
    bits = [(x >> i) & 1 for i in range(32)]
    if reverse:
        bits.reverse()
    field = bits[start:start+size]
    pad = (field[-1] if field else bits[-1]) if mode == 's' and size else 0
    return sum((field[i] if i < len(field) else pad) << i for i in range(32))


class Encoding(unittest.TestCase):
    def test_words(self):
        for word, *args in FIXED:
            for sm in sm50.MODELS:
                self.assertEqual(encode(*args, sm=sm)[0], word)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                encode('s', True, 'R', 4, sm=sm)
        for form, b in (('I', 1 << 19), ('I', -(1 << 19) - 1), ('R', 256),
                        ('C', (18, 0)), ('C', (2, 3)), ('C', (17, 65536))):
            with self.assertRaises(ValueError):
                encode('u', False, form, b)
        with self.assertRaises(ValueError):
            encode('insert', True, 'Rc', 4, (3, 8))


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Bitfield(unittest.TestCase):
    def check(self, cases, inputs=INPUTS):
        video.Video.batch(self, [(case, None) for case in cases], pixel, expected, inputs, 'sm50', constants, uint_output=True)

    def test_register(self):
        cases = list(FIXED)
        for mode, rev in MODES:
            base = 6 if mode == 'insert' else None
            for d, a, b in ((0, 4, 5), (4, 4, 5), (5, 4, 5), (0, 4, 4), (0, RZ, 5),
                            (0, 4, RZ), (RZ, 4, 5)):
                cases.append(encode(mode, rev, 'R', b, base, d, a))
            cases.append(encode(mode, rev, 'R', 5, base, d=4, skip=True))
        cases.extend(encode('insert', False, 'R', 5, c, d) for c, d in ((4, 0), (5, 0), (6, 6), (RZ, 0)))
        self.check(cases)

    def test_immediate(self):
        self.check([encode(mode, rev, 'I', r, 6 if mode == 'insert' else None)
                    for mode, rev in MODES for r in (*RANGES, -1, -0x7fef8, -(1 << 19), (1 << 19)-1)],
                   [(x, 0, y) for x, y in DATA])

    def test_folded(self):
        self.check([(*encode(mode, False, 'I', r), 0x81020304) for mode in ('u', 's')
                    for r in (0, 0x11f, 0x120, 0x2000, 0x2100, 0xffff)], [(0, 0, 0)])

    def test_constant(self):
        cases = []
        for cb in ((2, 0), (17, 0xfffc), (7, 0x8000), (12, 16)):
            for mode, rev in MODES:
                cases.append(encode(mode, rev, 'C', cb, 6 if mode == 'insert' else None))
            cases.append(encode('insert', False, 'Rc', 5, cb))
        self.check(cases)

    def test_mixed_inputs(self):
        for mode, rev in MODES:
            base = 6 if mode == 'insert' else None
            cases = [encode(mode, rev, 'R', 5, base), encode(mode, rev, 'C', (3, 4), base)]
            if base:
                cases.append(encode(mode, rev, 'Rc', 5, (3, 8)))
            inputs = sm50.integer_vectors(3 if base else 2, seed=0x5bf0)
            self.check(cases, inputs)


if __name__ == '__main__':
    unittest.main()
