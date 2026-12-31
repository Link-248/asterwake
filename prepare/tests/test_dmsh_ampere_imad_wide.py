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

"""SM86 IMAD.WIDE writes its carry to the same predicate bank that .X reads."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from ampere_uniform import encode_uniform_binary
import test_dmsh_ampere_bindless as fragment
from test_dmsh_maxwell_video import red_bits

fixture = fragment.fixture
inst = fixture.ampere_inst
K = 0xaaaaaaaa
M = 0xffffffff


def wide(d, a, b, c, *, uniform=True, immediate=False, pd=7, carry=None, signed=False, sm=86):
    if sm != 86 or pd not in range(8) or (carry is not None and carry not in range(7)):
        raise ValueError((sm, pd, carry))
    zero = 63 if uniform else 255
    if any(r not in range(zero + 1) for r in (a, c, d)) or any(r != zero and r % 2 for r in (c, d)):
        raise ValueError((d, a, c))
    if uniform:
        word = encode_uniform_binary(0x0a5, d, a, b, immediate=immediate)
    else:
        if not 0 <= b <= (M if immediate else 255):
            raise ValueError(b)
        word = int.from_bytes(inst(0x825 if immediate else 0x225, d, a, ((32, 32, b),)), 'little')
    source = 15 if carry is None else carry
    return (word | c << 64 | signed << 73 | (carry is not None) << 74 | pd << 81 | source << 87)


def pixel(observer, *, immediate=True, uniform=True, p=0, pd=None, up_init=False, p_init=False,
          d=6, signed=False, carry=None, k=K):
    """The fragment returns P, UP, a chained .X low word or either result word."""
    def set_pred(u, value):
        zero = 63 if u else 255
        return inst(0x28c if u else 0x20c, 0, zero,
                    ((32, 8, zero), (68, 3, 7), (76, 3, 7 * value),
                     (81, 3, p), (84, 3, 7), (87, 3, 7), (91, 1, u)))

    def mov(r, value):
        return inst(0x882 if uniform else 0x802, r, 0,
                    ((32, 32, value), (72, 4, 0 if uniform else 15), (91, 1, uniform)))

    def load(r, offset):
        fields = ((38, 16, offset), (54, 5, 3))
        if uniform:
            return inst(0xab9, r, 0, fields + ((73, 3, 4),))
        return inst(0xa02, r, 0, fields + ((72, 4, 15),))

    a = 8 if immediate else 10
    producer = wide(d, a, k if immediate else 12, 4, uniform=uniform, immediate=immediate,
                    pd=p if pd is None else pd, signed=signed, carry=carry)
    code = [fragment.pixel_header(), set_pred(False, p_init), set_pred(True, up_init),
            load(a, 0), load(4, 4), load(5, 8)]
    if not immediate:
        code.append(mov(12, k))
    code.append(producer.to_bytes(16, 'little'))

    if observer == 'p':
        code.append(inst(0x803, 0, 255, ((32, 32, 1 << p),)))
    elif observer == 'up':
        code.append(inst(0x883, 2, 63, ((32, 32, 1 << p), (91, 1, 1))))
        code.append(inst(0xc02, 0, 0, ((32, 6, 2), (72, 4, 15), (91, 1, 1))))
    else:
        if observer == 'chain':
            # Force both multiplicands or one multiplicand to zero. Only the carry survives.
            code.extend(mov(r, 0) for r in (8, 9, 10, 13))
            consumer = wide(4, 10, k if immediate else 13, 8, uniform=uniform,
                            immediate=immediate, carry=p)
            code.append(consumer.to_bytes(16, 'little'))
            result = 4
        else:
            assert observer in ('lo', 'hi')
            result = d + (observer == 'hi')
        code.append(inst(0xc02 if uniform else 0x202, 0, 0,
                         ((32, 8, result), (72, 4, 15), (91, 1, uniform))))
    code.append(inst(0x94d, fields=((87, 3, 7),)))
    return b''.join(code)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class WideCarry(unittest.TestCase):
    def test_words(self):
        for word, bits in (
                (wide(6, 8, K, 4, immediate=True, pd=0), 0x0f800004aaaaaaaa080678a5),
                (wide(4, 10, K, 8, immediate=True, carry=0), 0x080e0408aaaaaaaa0a0478a5),
                (wide(6, 10, 12, 4, pd=0), 0x0f8000040000000c0a0672a5),
                (wide(4, 10, 13, 8, carry=0), 0x080e04080000000d0a0472a5)):
            self.assertEqual(word, fixture.AMPERE_CTL | bits)
        for invalid in (dict(sm=70), dict(pd=8), dict(carry=7)):
            with self.assertRaises(ValueError):
                wide(6, 10, 12, 4, **invalid)

    def test_banks(self):
        for uniform in (True, False):
            for immediate in (True, False):
                for observer in ('p', 'up', 'chain'):
                    with self.subTest(uniform=uniform, immediate=immediate, observer=observer):
                        code = pixel(observer, uniform=uniform, immediate=immediate)
                        asm = fixture.IndexedFragmentInterpolation.translate(self, code, 'sm86')
                        for row in ((0, M, M), (1, 0, M), (2, 0, M), (1, M, M), (M, M, 0)):
                            a, lo, hi = row
                            carry = (a * K + (hi << 32) + lo) >> 64
                            live = observer == 'chain' or uniform == (observer == 'up')
                            self.assertEqual(red_bits(asm, row), carry if live else 0, row)
