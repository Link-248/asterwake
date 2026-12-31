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

"""SM86 FMNMX register modes, with exact FP32 input and output bits."""
import math
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_bindless as fragment
from test_dmsh_maxwell_video import red_bits

fixture = fragment.fixture
inst = fixture.ampere_inst


def fmnmx(*, ftz=False, nan=False, ma=0, mb=0, p=7, inv=False, a=4, b=5, d=0, sm=86):
    if sm != 86 or ma not in range(4) or mb not in range(4) or p not in range(8):
        raise ValueError((sm, ma, mb, p))
    return inst(0x209, d, a, (
        (32, 8, b), (62, 1, mb >> 1), (63, 1, mb & 1), (72, 2, ma),
        (80, 1, ftz), (81, 1, nan), (87, 3, p), (90, 1, inv)))


def pixel(word):
    x = int.from_bytes(word, 'little')
    d, p = x >> 16 & 255, x >> 87 & 7
    code = [fragment.pixel_header()]
    for reg in (4, 5, 6):
        code.append(inst(0xa02, reg, 0, ((38, 16, (reg - 4) * 4), (54, 5, 3), (72, 4, 15))))
    if p < 7:
        code.append(inst(0x804, 0, 6, ((32, 32, 1 << p),)))
    code.append(word)
    if d:
        code.append(inst(0x202, 0, 0, ((32, 8, d), (72, 4, 15))))
    code.append(inst(0x94d, fields=((87, 3, 7),)))
    return b''.join(code)


def reference(words, *, ftz=False, nan=False, ma=0, mb=0, p=7, inv=False, a=4, b=5, d=0):
    def source(reg, mod):
        raw = 0 if reg == 255 else words[reg - 4]
        value, = struct.unpack('<f', raw.to_bytes(4, 'little'))
        if ftz and abs(value) < 2 ** -126:
            value = math.copysign(0.0, value)
        if mod & 2:
            value = abs(value)
        return -value if mod & 1 else value

    take_min = (p == 7 or bool(words[2] & (1 << p))) != inv
    numbers = [v for v in (source(a, ma), source(b, mb)) if not math.isnan(v)]
    if not numbers or (nan and len(numbers) < 2):
        return 0x7fffffff
    chosen = (min if take_min else max)(numbers, key=lambda v: (v, math.copysign(1.0, v)))
    return int.from_bytes(struct.pack('<f', chosen), 'little')


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class FloatMinMax(unittest.TestCase):
    def check(self, **args):
        asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(fmnmx(**args)), 'sm86')
        self.assertNotIn(' FMin ', asm)
        self.assertNotIn(' FMax ', asm)
        for pair in ((1, 0x3f800000), (0x7f7fffff, 0x7f7fffff), (0x7f800000, 0x7f800000), (0x80000001, 0), (0, 0x80000000), (0x80000000, 0),
                     (0x7fffff, 0x800000), (0x80800000, 0x807fffff), (0xff800000, 0x7f800000),
                     (0xff800001, 0x80000001), (0x7f800001, 0xffc00000), (1, 0x7fc00001)):
            for selector in (0, 127):
                row = (*pair, selector)
                self.assertEqual(red_bits(asm, row), reference(row, **args), (args, row))

    def test_fields(self):
        mask = (1 << 105) - 1
        self.assertEqual(int.from_bytes(fmnmx(d=21, a=255, b=21, inv=True, ftz=True), 'little') & mask,
                         0x000000000781000000000015ff157209)
        self.assertEqual(int.from_bytes(fmnmx(d=5, a=0, b=5, inv=True, nan=True), 'little') & mask,
                         0x00000000078200000000000500057209)
        for invalid in (dict(sm=75), dict(ma=4), dict(mb=4), dict(p=8)):
            with self.assertRaises(ValueError):
                fmnmx(**invalid)

    def test_maximum_with_zero(self):
        for a, b, d in ((255, 5, 5), (4, 255, 4), (255, 5, 0), (4, 255, 0)):
            self.check(ftz=True, inv=True, a=a, b=b, d=d)
