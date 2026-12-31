"""Two-source uniform arithmetic encodings and reproducible input rows for SM86."""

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

from random import Random

from test_dmsh_indexed_interp import AMPERE_CTL


def encode_uniform_binary(op, dst, a, b, *, immediate=False, guard=7, sm=86):
    """Encode scalar uniform A with uniform or immediate B and no C."""
    if sm != 86:
        raise ValueError('expected SM86')
    form = 4 if immediate else 1
    fields = ((op, 0, 9), (form, 9, 3), (guard, 12, 4), (dst, 16, 6),
              (a, 24, 6), (b, 32, 32 if immediate else 6), (1, 91, 1))
    word = AMPERE_CTL
    for value, start, width in fields:
        if not 0 <= value < 1 << width:
            raise ValueError((start, width, value))
        word |= value << start
    return word


def input_rows(count, *, narrow=(), seed=86):
    """Generate 100 rows per source pair, biasing bit counts toward 0 through 31."""
    rng = Random(seed)
    for _ in range(count * count * 100):
        yield tuple(rng.getrandbits(5 if i in narrow and rng.getrandbits(1) else 32)
                    for i in range(count))
